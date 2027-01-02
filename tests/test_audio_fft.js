const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const source = fs.readFileSync(path.join(__dirname, '../web/openwebrx/openwebrx.js'), 'utf8');
const start = source.indexOf('function wf_audio_FFT(audio_data, samps)');
const end = source.indexOf('\n/*\n         // 2048 real samples', start);
assert(start >= 0 && end > start, 'audio FFT function must be present');

function run(samples, compressed) {
    const calls = [];
    const context = {
        console: { log() {} },
        Math,
        Float32Array,
        Array,
        wf: { audioFFT_active: true, aper: 0 },
        kiwi: { aper_e: { auto: 1 } },
        wf_mm: '',
        cur_mode: 'am',
        audio_mode_iq: false,
        audio_compression: compressed,
        isDefined: value => value !== undefined,
        kiwi_load_js_polled: () => true,
        ext_is_IQ_or_stereo_curmode: () => false,
        ext_mode: () => ({ LSB_SAL: false }),
        waterfall_queue: [],
        afft: {
            init: false,
            comp_1x: false,
            samps: 0,
            prev_lsb: false,
            window_512: new Float32Array(512),
            window_1k: new Float32Array(1024),
            window_2k: new Float32Array(2048),
            pwr_dB: new Float32Array(1024),
            dBi: [0, 0]
        },
        ooura32: {
            FFT(size, options) {
                return { size, options, fft() { calls.push(size); } };
            },
            scalarArrayFactory(offt) { return new Float32Array(offt.size * 2); },
            vectorArrayFactory(offt) { return new Float32Array(offt.size * 2); }
        }
    };
    vm.createContext(context);
    vm.runInContext(source.slice(start, end), context, { filename: 'audio_fft.js' });
    context.wf_audio_FFT(new Float32Array(samples), samples);
    return { context, calls };
}

let result = run(512, true);
assert.strictEqual(result.context.afft.size, 512);
assert.deepStrictEqual(result.calls, [512]);
assert.strictEqual(result.context.waterfall_queue.length, 1);

result = run(512, false);
assert.strictEqual(result.context.afft.size, 512);
assert.deepStrictEqual(result.calls, [512]);

result = run(2048, true);
assert.strictEqual(result.context.afft.size, 1024);
assert.deepStrictEqual(result.calls, [1024, 1024]);
assert.strictEqual(result.context.waterfall_queue.length, 2);

console.log('audio FFT tests passed');
