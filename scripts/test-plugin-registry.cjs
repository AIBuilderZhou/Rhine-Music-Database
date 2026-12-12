const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const readline = require('node:readline');
const { spawn } = require('node:child_process');
const { PluginRegistry } = require('../MusicBridge/core/registry.cjs');
const {
    assertValid,
    normalizeLyricsRomanization,
    normalizePluginResult,
} = require('../MusicBridge/plugins/sdk/models.cjs');
const {
    checkCompatibility,
    compareVersions,
    createHostContext,
} = require('../MusicBridge/plugins/sdk/compatibility.cjs');

const DEFAULT_ENTRY = `module.exports = {
    create(host) {
        globalThis.__registryCreateCalls = (globalThis.__registryCreateCalls || 0) + 1;
        return {
            host,
            dispatchNative: async (operation) => ({ operation, provider: host.manifest.id }),
            dispatchRoute: async (route) => ({ route }),
        };
    },
};`;

function manifest(id, routes = {}, extra = {}) {
    return {
        schemaVersion: 2,
        apiVersion: '2.0',
        id,
        version: '1.0.0',
        entry: { file: 'entry.cjs' },
        routes,
        ...extra,
    };
}

function createRegistry(t, plugins, options) {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'rhine-registry-'));
    for (const [name, plugin] of Object.entries(plugins)) {
        const directory = path.join(root, name);
        fs.mkdirSync(directory, { recursive: true });
        const value = plugin.manifest;
        fs.writeFileSync(
            path.join(directory, 'manifest.json'),
            typeof value === 'string' ? value : JSON.stringify(value),
        );
        if (plugin.entry !== null) {
            fs.writeFileSync(path.join(directory, 'entry.cjs'), plugin.entry ?? DEFAULT_ENTRY);
        }
    }
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    return new PluginRegistry(root, options);
}

test('discovers manifests and resolves legacy, prefix and status lookups', (t) => {
    const registry = createRegistry(t, {
        first: { manifest: manifest('first', { legacyRoutes: ['/alpha'], prefixes: ['/first'] }) },
        second: { manifest: manifest('second', { legacyRoutes: ['/beta'], prefixes: ['/second'] }) },
    });
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['first', 'second'],
    );
    assert.equal(registry.has('first'), true);
    assert.equal(registry.has('missing'), false);
    assert.equal(registry.status('first'), 'bundled');
    assert.equal(registry.status('missing'), 'missing');
    assert.equal(registry.legacyProvider('/alpha'), 'first');
    assert.equal(registry.legacyProvider('/nope'), null);
    assert.deepEqual(registry.prefixProvider('/first/song/url'), {
        provider: 'first',
        route: '/song/url',
    });
    assert.deepEqual(registry.prefixProvider('/second'), { provider: 'second', route: '/' });
    assert.equal(registry.prefixProvider('/firstly'), null);
    assert.deepEqual(registry.getProblems(), []);
});

test('resolves default and capability only when unambiguous', (t) => {
    const registry = createRegistry(t, {
        alpha: {
            manifest: manifest(
                'alpha',
                {},
                {
                    display: { name: 'Alpha', default: true },
                    operations: { search: true },
                    capabilities: { playback: true },
                },
            ),
        },
        beta: { manifest: manifest('beta') },
    });
    assert.equal(registry.default(), 'alpha');
    assert.equal(registry.can('alpha', 'search'), true);
    assert.equal(registry.can('alpha', 'playback'), true);
    assert.equal(registry.can('alpha', 'mutate'), false);
    assert.equal(registry.supportsOperation('alpha', 'search'), true);
    assert.equal(registry.supportsOperation('alpha', 'playback'), false);
    assert.equal(registry.can('missing', 'search'), false);
});

test('returns no default when none or several plugins claim it', (t) => {
    const none = createRegistry(t, { plugin: { manifest: manifest('plugin') } });
    assert.equal(none.default(), null);
    const several = createRegistry(t, {
        first: { manifest: manifest('first', {}, { display: { name: 'First', default: true } }) },
        second: { manifest: manifest('second', {}, { display: { name: 'Second', default: true } }) },
    });
    assert.equal(several.list().length, 2);
    assert.equal(several.default(), null);
});

test('user plugin root overrides bundled plugins with the same id', (t) => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'rhine-registry-'));
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));
    const write = (directory, version) => {
        fs.mkdirSync(directory, { recursive: true });
        fs.writeFileSync(
            path.join(directory, 'manifest.json'),
            JSON.stringify(manifest('plugin', { legacyRoutes: ['/search'] }, { version })),
        );
        fs.writeFileSync(path.join(directory, 'entry.cjs'), DEFAULT_ENTRY);
    };
    const bundled = path.join(root, 'bundled');
    const user = path.join(root, 'user');
    write(path.join(bundled, 'plugin'), '1.0.0');
    write(path.join(user, 'plugin'), '2.0.0');
    const registry = new PluginRegistry(bundled, { userRoot: user });
    assert.equal(registry.list()[0].version, '2.0.0');
    assert.equal(registry.legacyProvider('/search'), 'plugin');
});

test('skips disabled plugins', (t) => {
    const registry = createRegistry(
        t,
        { plugin: { manifest: manifest('plugin', { legacyRoutes: ['/search'] }) } },
        { disabled: ['plugin'] },
    );
    assert.deepEqual(registry.list(), []);
    assert.equal(registry.has('plugin'), false);
    assert.equal(registry.legacyProvider('/search'), null);
});

test('ignores staging and backup directories', (t) => {
    const registry = createRegistry(t, {
        '.staging-plugin': { manifest: manifest('plugin', { legacyRoutes: ['/one'] }) },
        '.backup-plugin': { manifest: manifest('plugin', { legacyRoutes: ['/two'] }) },
        plugin: { manifest: manifest('plugin', { legacyRoutes: ['/three'] }) },
    });
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['plugin'],
    );
    assert.equal(registry.legacyProvider('/three'), 'plugin');
    assert.deepEqual(registry.getProblems(), []);
});

test('rejects duplicate provider ids', (t) => {
    const registry = createRegistry(t, {
        first: { manifest: manifest('duplicate', { legacyRoutes: ['/one'] }) },
        second: { manifest: manifest('duplicate', { legacyRoutes: ['/two'] }) },
    });
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['duplicate'],
    );
    assert.equal(registry.legacyProvider('/one'), 'duplicate');
    assert.equal(registry.legacyProvider('/two'), null);
    assert.deepEqual(
        registry.getProblems().map(({ directory, code }) => ({ directory, code })),
        [{ directory: 'second', code: 'plugin.conflict' }],
    );
});

test('rejects duplicate and overlapping routes', (t) => {
    const registry = createRegistry(t, {
        first: {
            manifest: manifest('first', { legacyRoutes: ['/search'], prefixes: ['/shared'] }),
        },
        legacy: { manifest: manifest('legacy', { legacyRoutes: ['/search'] }) },
        prefix: { manifest: manifest('prefix', { prefixes: ['/shared'] }) },
        nested: { manifest: manifest('nested', { prefixes: ['/shared/extra'] }) },
    });
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['first'],
    );
    assert.deepEqual(
        registry.getProblems().map(({ directory, code }) => ({ directory, code })),
        [
            { directory: 'legacy', code: 'route.duplicate' },
            { directory: 'nested', code: 'route.duplicate' },
            { directory: 'prefix', code: 'route.duplicate' },
        ],
    );
});

test('rejects incompatible schema and api versions', (t) => {
    const registry = createRegistry(
        t,
        {
            current: { manifest: manifest('current') },
            'api-2-1': {
                manifest: manifest('api-2-1', {}, { apiVersion: '2.1', requiresClient: '>=1.4.0' }),
            },
            'newer-minor': {
                manifest: manifest('newer-minor', {}, { apiVersion: '2.2', requiresClient: '>=1.4.0' }),
            },
            'newer-major': { manifest: manifest('newer-major', {}, { apiVersion: '3.0' }) },
            'old-schema': { manifest: manifest('old-schema', {}, { schemaVersion: 1 }) },
        },
        { context: createHostContext({ clientVersion: '1.4.0' }) },
    );
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['api-2-1', 'current'],
    );
    assert.deepEqual(
        registry.getProblems().map(({ code }) => code),
        ['plugin.incompatible', 'plugin.incompatible', 'plugin.incompatible'],
    );
});

test('rejects malformed manifests without blocking valid plugins', (t) => {
    const registry = createRegistry(t, {
        'broken-json': { manifest: '{' },
        'missing-id': { manifest: manifest(undefined) },
        'missing-entry': { manifest: { ...manifest('missing-entry'), entry: undefined } },
        'bad-routes': { manifest: manifest('bad-routes', { prefixes: '/bad' }) },
        valid: { manifest: manifest('valid') },
    });
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['valid'],
    );
    assert.deepEqual(
        registry.getProblems().map(({ code }) => code),
        ['manifest.invalid', 'manifest.invalid', 'manifest.invalid', 'manifest.invalid'],
    );
});

test('loads each request with the current host and a fresh adapter', async (t) => {
    globalThis.__registryCreateCalls = 0;
    const registry = createRegistry(t, { plugin: { manifest: manifest('plugin') } });
    const first = { tag: 'first' };
    const second = { tag: 'second' };
    const firstAdapter = await registry.load('plugin', first);
    const secondAdapter = await registry.load('plugin', second);
    assert.notEqual(firstAdapter, secondAdapter);
    assert.equal(globalThis.__registryCreateCalls, 2);
    assert.equal(firstAdapter.host, first);
    assert.equal(secondAdapter.host, second);
    assert.equal(first.manifest.id, 'plugin');
    assert.equal(second.manifest.id, 'plugin');
    assert.equal(first.context.apiVersion, '2.1');
    assert.equal(first.checkCompatibility().legacy, true);
    assert.equal(Object.isFrozen(first.context.features.interfaces), true);
    assert.equal(await registry.load('missing', first), null);
});

test('dispatches existing plugins and reports missing ones', async (t) => {
    const registry = createRegistry(t, { plugin: { manifest: manifest('plugin') } });
    const host = {};
    assert.deepEqual(await registry.dispatchNative('plugin', 'search', [], host), {
        operation: 'search',
        provider: 'plugin',
    });
    assert.deepEqual(await registry.dispatchRoute('plugin', '/search', {}, host), {
        route: '/search',
    });
    for (const call of [
        () => registry.dispatchNative('missing', 'search', [], {}),
        () => registry.dispatchRoute('missing', '/search', {}, {}),
    ]) {
        await assert.rejects(call, (error) => error.code === 404 && error.errorKey === 'plugin.missing');
    }
});

test('reports broken entries as plugin.load-failed', async (t) => {
    const registry = createRegistry(t, {
        'no-create': { manifest: manifest('no-create'), entry: 'module.exports = {};' },
        'missing-file': {
            manifest: manifest('missing-file'),
            entry: null,
        },
        throws: {
            manifest: manifest('throws'),
            entry: 'module.exports = { create() { throw new Error("boom"); } };',
        },
    });
    assert.equal(registry.has('missing-file'), false);
    assert.equal(
        registry.getProblems().find((problem) => problem.id === 'missing-file').code,
        'plugin.load-failed',
    );
    for (const id of ['no-create', 'throws']) {
        await assert.rejects(
            () => registry.load(id, {}),
            (error) => error.code === 503 && error.errorKey === 'plugin.load-failed',
        );
    }
});

test('pauses a plugin after create fails and keeps request errors local to a healthy adapter', async (t) => {
    globalThis.__failedCreateCalls = 0;
    const registry = createRegistry(t, {
        failure: {
            manifest: manifest('failure'),
            entry: `module.exports = { create() {
                globalThis.__failedCreateCalls += 1;
                throw new Error('side effect must not repeat');
            } };`,
        },
        healthy: {
            manifest: manifest('healthy'),
            entry: `module.exports = { create() { return {
                dispatchNative() { throw new Error('provider request failed'); },
            }; } };`,
        },
    });
    await assert.rejects(
        () => registry.load('failure', {}),
        (error) => error === registry.loadFailure('failure'),
    );
    await assert.rejects(() => registry.load('failure', {}), { errorKey: 'plugin.load-failed' });
    assert.equal(globalThis.__failedCreateCalls, 1);
    await assert.rejects(
        () => registry.dispatchNative('healthy', 'search', [], {}),
        /provider request failed/,
    );
    assert.equal(registry.loadFailure('healthy'), undefined);
    assert.ok(await registry.load('healthy', {}));
});

test('compares strict SemVer including pre-releases, large numeric components and build metadata', () => {
    assert.equal(compareVersions('1.10.0', '1.9.0'), 1);
    assert.equal(compareVersions('1.0.1-rc.10', '1.0.1-rc.9'), 1);
    assert.equal(compareVersions('1.0.1-rc.10', '1.0.1'), -1);
    assert.equal(compareVersions('1.0.1+sha.5', '1.0.1+sha.6'), 0);
    assert.equal(compareVersions('1.0.1-rc.01', '1.0.1'), null);
    assert.equal(compareVersions('1.0.1\n', '1.0.1'), null);
    assert.equal(compareVersions('9007199254740993.0.0', '9007199254740992.0.0'), 1);
});

test('matches client, SDK and runtime constraints and verifies platform features', () => {
    const declared = manifest(
        'example',
        {},
        {
            apiVersion: '2.1',
            requiresHost: '>=2.1 <3.0',
            requiresClient: '>=1.4.0-rc.2 <1.5.0 || >=1.6.0 <1.7.0',
            requiresHostFeatures: { interfaces: ['compatibility'], operations: ['trackPage'] },
            runtime: { platforms: ['ios'], requiresVersion: '>=18.0.0 <19.0.0', hosting: ['module'] },
        },
    );
    const accepted = { clientVersion: '1.4.1', platform: 'ios', runtimeVersion: '18.20.4' };
    const check = (values) => checkCompatibility(declared, createHostContext({ ...accepted, ...values }));
    assert.equal(check({}).compatible, true);
    assert.equal(check({ clientVersion: '1.4.0-rc.1' }).compatible, true);
    assert.equal(check({ clientVersion: '1.4.0-rc.2+dev.sha' }).compatible, true);
    assert.equal(check({ clientVersion: '1.3.9' }).compatible, false);
    assert.equal(check({ clientVersion: '1.6.9' }).compatible, true);
    assert.equal(check({ clientVersion: 'commitSHA' }).compatible, true);
    assert.equal(createHostContext({ clientVersion: '1.4.0-rc.2+dev.sha' }).clientVersion, null);
    assert.equal(check({ clientVersion: '', platform: 'macos' }).code, 'plugin.platform');
    assert.equal(
        checkCompatibility(
            { ...declared, requiresClient: 'not-a-range' },
            createHostContext({ clientVersion: '' }),
        ).code,
        'manifest.invalid',
    );
    assert.equal(
        checkCompatibility(
            { ...declared, requiresClient: undefined },
            createHostContext({ clientVersion: '' }),
        ).compatible,
        false,
    );
    assert.equal(
        checkCompatibility(
            { ...declared, requiresHost: '>=9999.0' },
            createHostContext({ clientVersion: '' }),
        ).code,
        'plugin.incompatible',
    );
    assert.equal(check({ apiVersion: '2.0' }).code, 'plugin.incompatible');
    assert.equal(check({ platform: 'macos' }).code, 'plugin.platform');
    assert.equal(check({ runtimeVersion: '26.8.1' }).code, 'plugin.runtime');
    assert.equal(
        checkCompatibility(
            { ...declared, requiresHostFeatures: { capabilities: ['officialPlayback'] } },
            createHostContext(accepted),
        ).code,
        'plugin.features',
    );
    assert.equal(
        checkCompatibility({ ...declared, id: 'example\n' }, createHostContext(accepted)).compatible,
        false,
    );
    assert.equal(
        checkCompatibility({ ...declared, apiVersion: '2.0.0-rc.1' }, createHostContext(accepted)).compatible,
        false,
    );
    declared.requiresHostFeatures.operations.push('futureOperation');
    assert.equal(check({}).code, 'plugin.features');
});

test('discovers plugins without enforcing requiresClient on development builds', (t) => {
    const registry = createRegistry(
        t,
        {
            plugin: {
                manifest: manifest('plugin', {}, { apiVersion: '2.1', requiresClient: '>=9999.0.0' }),
            },
        },
        { context: createHostContext({ clientVersion: '1.4.1+dev.sha' }) },
    );
    assert.deepEqual(
        registry.list().map((entry) => entry.id),
        ['plugin'],
    );
    assert.deepEqual(registry.getProblems(), []);
});

test('rejects unknown legacy contracts and skips their top-level code during discovery', (t) => {
    globalThis.__legacyEntryEvaluated = false;
    const entry = 'globalThis.__legacyEntryEvaluated = true;';
    const registry = createRegistry(t, {
        legacy: { manifest: manifest('legacy', {}, { requiresHost: '>=2.0 <3.0' }), entry },
        unsupported: { manifest: manifest('unsupported', {}, { apiVersion: '2.1' }), entry },
        malformed: { manifest: manifest('malformed', {}, { apiVersion: '' }), entry },
    });
    assert.deepEqual(
        registry.list().map(({ id }) => id),
        ['legacy'],
    );
    assert.equal(registry.catalog()[0].compatibility.legacy, true);
    assert.equal(globalThis.__legacyEntryEvaluated, false);
});

test('playlist details tolerate missing artist names without rejecting the page', () => {
    const provider = 'netease';
    const track = (index, artistName) => ({
        provider,
        kind: 'song',
        id: String(index),
        key: provider + ':song:' + index,
        title: 'Track ' + index,
        artist: artistName,
        artists: [{ id: 'artist-' + index, name: artistName }],
    });
    const tracks = Array.from({ length: 769 }, (_, index) => track(index + 1, 'Artist'));
    tracks[768] = track(769, '');
    tracks[767] = track(768, '   ');
    const playlist = {
        provider,
        kind: 'playlist',
        id: 'playlist-166',
        key: provider + ':playlist:playlist-166',
        title: 'Issue 166',
        artist: 'Creator',
        artists: [],
        trackCount: tracks.length,
    };
    const value = [playlist, tracks, tracks.map((item) => item.id)];
    assert.throws(
        () => assertValid('detail', value),
        /detail\[1\]\.items\[768\]\.artists\[0\]\.name: too short/,
    );
    const normalized = normalizePluginResult('detail', value);

    assert.equal(normalized[1][767].artists.length, 0);
    assert.equal(normalized[1][768].artists.length, 0);
    assert.equal(normalized[1][766].artists[0].name, 'Artist');
    assert.equal(assertValid('detail', normalized), normalized);
});

test('error-like and command-like metadata stays literal playlist text', () => {
    const provider = 'netease';
    const value = [
        {
            provider,
            kind: 'playlist',
            id: 'playlist-metadata',
            key: provider + ':playlist:playlist-metadata',
            title: 'NULL',
            artist: 'Creator',
            artists: [],
            trackCount: 1,
        },
        [
            {
                provider,
                kind: 'song',
                id: '502',
                key: provider + ':song:502',
                title: '502 ECONNRESET',
                artist: 'exec("reboot now")',
                artists: [{ id: 'artist-502', name: 'exec("reboot now")' }],
            },
        ],
        ['502'],
    ];
    const normalized = normalizePluginResult('detail', value);

    assert.equal(normalized[0].title, 'NULL');
    assert.equal(normalized[1][0].title, '502 ECONNRESET');
    assert.equal(normalized[1][0].artists[0].name, 'exec("reboot now")');
    assert.equal(assertValid('detail', normalized), normalized);
    assert.throws(
        () => assertValid('detail', [{ ...normalized[0], title: null }, normalized[1], normalized[2]]),
        /detail\[0\]\.title: expected string/,
    );
});

test('worker accepts a 769-track playlist ending with an empty artist name', async (t) => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'rhine-worker-166-'));
    const plugin = path.join(root, 'alpha');
    fs.mkdirSync(plugin, { recursive: true });
    const manifest = JSON.parse(
        fs.readFileSync('MusicBridge/plugins/sdk/fixtures/plugins/alpha/manifest.json', 'utf8'),
    );
    fs.writeFileSync(path.join(plugin, 'manifest.json'), JSON.stringify(manifest));
    fs.writeFileSync(
        path.join(plugin, 'index.cjs'),
        `module.exports = { create() { return { async dispatchNative(operation, args) {
            const tracks = Array.from({ length: 769 }, (_, index) => ({
                provider: 'alpha',
                kind: 'song',
                id: String(index + 1),
                key: 'alpha:song:' + (index + 1),
                title: index === 0 ? '502 ECONNRESET' : 'Track ' + (index + 1),
                artist: index === 768 ? '' : index === 1 ? 'exec("reboot now")' : 'Artist',
                artists: [{
                    id: 'artist-' + (index + 1),
                    name: index === 768 ? '' : index === 1 ? 'exec("reboot now")' : 'Artist',
                }],
            }));
            return [args[0], tracks, tracks.map((track) => track.id)];
        } }; } };`,
    );
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));

    const child = spawn(process.execPath, ['MusicBridge/worker.cjs'], {
        cwd: path.resolve(__dirname, '..'),
        stdio: ['pipe', 'pipe', 'inherit'],
    });
    t.after(() => {
        if (!child.killed) {
            child.kill();
        }
    });
    const lines = readline.createInterface({ input: child.stdout });
    const response = new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error('worker response timed out')), 5000);
        lines.once('line', (line) => {
            clearTimeout(timer);
            try {
                resolve(JSON.parse(line));
            } catch (error) {
                reject(error);
            }
        });
    });

    child.stdin.write(
        JSON.stringify({
            control: 'plugins.configure',
            userRoot: root,
            disabled: [],
            clientVersion: '0.4.0',
            platform: 'win32',
        }) + '\n',
    );
    await new Promise((resolve) => setTimeout(resolve, 10));
    child.stdin.write(
        JSON.stringify({
            id: 166,
            route: '/plugin/alpha/detail',
            params: {
                args: [
                    {
                        provider: 'alpha',
                        kind: 'playlist',
                        id: 'playlist-166',
                        key: 'alpha:playlist:playlist-166',
                        title: 'NULL',
                        artist: 'Creator',
                        artists: [],
                        trackCount: 769,
                    },
                ],
            },
        }) + '\n',
    );
    const body = await response;
    child.stdin.end();

    assert.equal(body.body.code, 200);
    assert.equal(body.body.value[1].length, 769);
    assert.equal(body.body.value[0].title, 'NULL');
    assert.equal(body.body.value[1][0].title, '502 ECONNRESET');
    assert.equal(body.body.value[1][1].artists[0].name, 'exec("reboot now")');
    assert.deepEqual(body.body.value[1][768].artists, []);
});

test('lyrics plugins can supply line or word romanization for each track', () => {
    const line = { offsetMs: 200, lines: [{ startMs: 1200, text: 'kyou' }] };
    const word = {
        offsetMs: -100,
        lines: [{ startMs: 900, text: 'kyou', words: [{ startMs: 900, endMs: 1300, text: 'kyou' }] }],
    };

    for (const source of ['alpha', 'beta']) {
        const lyrics = {
            version: 1,
            source,
            timing: 'line',
            offsetMs: 0,
            lines: [{ startMs: 1000, text: '今日' }],
        };
        assert.equal(assertValid('lyrics', lyrics), lyrics);
        const cantonese = { ...lyrics, language: 'yue-HK', romanization: { line, scheme: 'jyutping' } };
        assert.deepEqual(assertValid('lyrics', normalizeLyricsRomanization(cantonese)), cantonese);
        for (const romanization of [{ line }, { word }, { line, word }]) {
            const withRomanization = { ...lyrics, romanization };
            assert.deepEqual(
                assertValid('lyrics', normalizeLyricsRomanization(withRomanization)),
                withRomanization,
            );
        }

        const malformed = { ...lyrics, romanization: { line: { ...line, offsetMs: 20000 }, word } };
        assert.throws(() => assertValid('lyrics', malformed), /lyrics\.romanization\.line\.offsetMs/);
        assert.deepEqual(assertValid('lyrics', normalizeLyricsRomanization(malformed)), {
            ...lyrics,
            romanization: { word },
        });
        assert.deepEqual(
            normalizeLyricsRomanization({ ...lyrics, romanization: 'raw platform data' }),
            lyrics,
        );
        assert.deepEqual(
            normalizeLyricsRomanization({ ...lyrics, romanization: { line: { ...line, lines: [] } } }),
            lyrics,
        );
    }
    assert.equal(assertValid('lyrics', normalizeLyricsRomanization(null)), null);
});

test('validates playbackReport contracts and worker allowlist gating', async (t) => {
    const context = createHostContext({ clientVersion: '1.3.26', platform: 'darwin' });
    assert.equal(context.features.operations.includes('playbackReport'), true);

    const validReport = {
        reported: true,
        skipped: false,
        sessionId: 'AB12CD34EF56',
        steps: { relay: true, plv: true, playcount: false },
    };
    assert.equal(assertValid('playbackReport', validReport), validReport);
    assert.throws(() => assertValid('playbackReport', { skipped: true }), /playbackReport\.reported/);
    assert.throws(
        () => assertValid('playbackReport', { reported: true, steps: { plv: 'yes' } }),
        /playbackReport\.steps\.plv/,
    );

    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'rhine-worker-report-'));
    const writePlugin = (id, allowReport) => {
        const directory = path.join(root, id);
        fs.mkdirSync(directory, { recursive: true });
        const value = manifest(id, {}, { operations: allowReport ? { playbackReport: true } : {} });
        fs.writeFileSync(path.join(directory, 'manifest.json'), JSON.stringify(value));
        fs.writeFileSync(
            path.join(directory, 'entry.cjs'),
            `module.exports = { create() { return {
                async dispatchNative(operation, args) {
                    if (operation === 'playbackReport') {
                        return { reported: true, sessionId: args[0]?.sessionId || 'DEFAULT12345', steps: { plv: true } };
                    }
                    return null;
                }
            }; } };`,
        );
    };
    writePlugin('alpha', true);
    writePlugin('beta', false);
    t.after(() => fs.rmSync(root, { recursive: true, force: true }));

    const child = spawn(process.execPath, ['MusicBridge/worker.cjs'], {
        cwd: path.resolve(__dirname, '..'),
        stdio: ['pipe', 'pipe', 'inherit'],
    });
    t.after(() => {
        if (!child.killed) {
            child.kill();
        }
    });
    const lines = readline.createInterface({ input: child.stdout });
    const pending = new Map();
    lines.on('line', (line) => {
        const message = JSON.parse(line);
        const resolve = pending.get(message.id);
        if (resolve) {
            pending.delete(message.id);
            resolve(message);
        }
    });
    const send = (id, route, params) =>
        new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error('worker timeout for ' + route)), 5000);
            pending.set(id, (msg) => {
                clearTimeout(timer);
                resolve(msg);
            });
            child.stdin.write(JSON.stringify({ id, route, params }) + '\n');
        });

    child.stdin.write(
        JSON.stringify({
            control: 'plugins.configure',
            userRoot: root,
            disabled: [],
            clientVersion: '1.3.26',
            platform: 'darwin',
        }) + '\n',
    );
    await new Promise((resolve) => setTimeout(resolve, 10));

    const allowed = await send(201, '/plugin/alpha/playbackReport', {
        args: [{ event: 'start', sessionId: 'SESSION12345' }],
    });
    assert.equal(allowed.body.code, 200);
    assert.equal(allowed.body.value.reported, true);
    assert.equal(allowed.body.value.sessionId, 'SESSION12345');

    const denied = await send(202, '/plugin/beta/playbackReport', {
        args: [{ event: 'start', sessionId: 'SESSION12345' }],
    });
    assert.equal(denied.body.code, 400);
    assert.equal(denied.body.errorKey, 'provider.unsupported');
    child.stdin.end();
});
