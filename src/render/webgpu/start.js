// Negotiate before main without suspending the C game loop.
Module['preRun'] = Module['preRun'] || [];
Module['preRun'].push(function () {
    Module['addRunDependency']('webgpu');
    (async function () {
        if (!navigator.gpu) throw Error('WebGPU unavailable');
        const a = await navigator.gpu.requestAdapter();
        if (!a) throw Error('No WebGPU adapter');
        const d = await a.requestDevice();
        if (!Module['canvas'].getContext('webgpu')) {
            d.destroy();
            throw Error('No WebGPU canvas');
        }
        d.addEventListener('uncapturederror', e => console.error('WebGPU:', e.error.message));
        d.lost.then(info => console.error('WebGPU device lost', info.message));
        const info = a.info || {};
        console.log('WebGPU adapter', info.vendor, info.architecture, 'fallback', info.isFallbackAdapter);
        Module['preinitializedWebGPUDevice'] = d;
    })().catch(function (error) {
        console.error(error);
        if (location.pathname.endsWith('/webgpu/tak-re.html') && new URLSearchParams(location.search).has('paired')) {
            const fallback = new URL('../webgl/tak-re.html', location.href);
            fallback.search = location.search;
            fallback.hash = location.hash;
            fallback.searchParams.set('gpuFallback', '1');
            location.replace(fallback);
        } else {
            document.body.textContent = 'WebGPU startup failed. Launch the WebGL build. ' + error;
        }
    }).then(function () {
        if (Module['preinitializedWebGPUDevice']) Module['removeRunDependency']('webgpu');
    });
});
