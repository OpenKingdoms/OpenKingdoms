// Run with node scripts/test_webgpu_start.js. Exercise the actual pre-js.
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const source = fs.readFileSync(path.join(__dirname, '../src/render/webgpu/start.js'), 'utf8');

async function check(failure, paired = true) {
    let dependency = 0, redirect, destroyed = false;
    const location = new URL('https://localhost/webgpu/tak-re.html?args=--view3d#match');
    if (paired) location.searchParams.set('paired', '1');
    location.replace = url => { redirect = new URL(url); };
    const device = {
        addEventListener() {}, lost: new Promise(() => {}),
        destroy() { destroyed = true; }
    };
    const adapter = {
        info: failure === 'noinfo' ? undefined : {}, async requestDevice() {
            if (failure === 'device') throw new Error('no device');
            return device;
        }
    };
    const Module = {
        canvas: {getContext: mode => mode === 'webgpu' && failure !== 'canvas'},
        addRunDependency() { dependency++; },
        removeRunDependency() { dependency--; }
    };
    const navigator = failure === 'missing' ? {} : {
        gpu: {requestAdapter: async () => failure === 'adapter' ? null : adapter}
    };
    const document = {body: {}};
    vm.runInNewContext(source, {Module, location, navigator, document, URL, URLSearchParams,
                                console: {log() {}, error() {}}});
    Module.preRun[0]();
    await new Promise(resolve => setImmediate(resolve));
    if (failure === 'noinfo') failure = null;  /* older browsers have no GPUAdapter.info */
    assert.equal(dependency, failure ? 1 : 0);
    assert.equal(destroyed, failure === 'canvas');
    if (failure && paired) {
        assert.equal(redirect.pathname, '/webgl/tak-re.html');
        assert.equal(redirect.searchParams.get('args'), '--view3d');
        assert.equal(redirect.searchParams.get('gpuFallback'), '1');
        assert.equal(redirect.hash, '#match');
    } else {
        assert.equal(redirect, undefined);
        if (failure) assert.match(document.body.textContent, /startup failed/);
        else assert.equal(Module.preinitializedWebGPUDevice, device);
    }
}

(async () => {
    for (const issue of [null, 'noinfo', 'missing', 'adapter', 'device', 'canvas']) await check(issue);
    await check('missing', false);
    console.log('WebGPU startup checks passed');
})().catch(error => { console.error(error); process.exitCode = 1; });
