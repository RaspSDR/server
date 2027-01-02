const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

function AudioBuffer() {}
AudioBuffer.prototype.copyToChannel = function() {};

const context = {
    AudioBuffer,
    ArrayBuffer,
    DataView,
    Date,
    Error,
    Float32Array,
    Int16Array,
    Math,
    Uint8Array,
    console: { log() {} }
};
vm.createContext(context);
vm.runInContext(fs.readFileSync(path.join(__dirname, '../web/openwebrx/audio.js'), 'utf8'), context);

assert.strictEqual(context.audio.buffer_size, 4096);

function reset() {
    Object.assign(context, {
        audio_output_rate: 48000,
        audio_buffer_size: 4096,
        audio_buffer_adaptive: true,
        audio_buffer_base_length_sec: 0.12,
        audio_buffer_min_length_sec: 0.12,
        audio_buffer_max_length_sec: 1.0,
        audio_buffer_rtt_sec: 0,
        audio_buffer_jitter_sec: 0
    });
    context.audio_buffer_limits();
}

reset();
const localMinimum = context.audio_min_nbuf;
assert.strictEqual(localMinimum, 2);
assert(context.audio_max_nbuf > localMinimum);

context.audio_buffer_rtt_sec = 0.4;
context.audio_buffer_jitter_sec = 0.1;
context.audio_buffer_limits();
assert(context.audio_min_nbuf > localMinimum);

reset();
context.audio_buffer_underrun();
assert(context.audio_buffer_min_length_sec > 0.12);
assert(context.audio_min_nbuf >= localMinimum);

reset();
context.audio_rtt_sent = Date.now() - 400;
context.audio_rtt_done({ stream: 'SND' });
assert(context.audio_rtt_ms >= 350);
assert(context.audio_buffer_rtt_sec >= 0.35);

reset();
context.audio_buffer_adaptive = false;
context.audio_buffer_min_length_sec = 0.2;
context.audio_buffer_max_length_sec = 0.6;
context.audio_buffer_limits();
assert.strictEqual(context.audio_min_nbuf, 3);
assert.strictEqual(context.audio_max_nbuf, 8);
context.audio_buffer_underrun();
assert.strictEqual(context.audio_buffer_min_length_sec, 0.2);

console.log('audio buffer tests passed');
