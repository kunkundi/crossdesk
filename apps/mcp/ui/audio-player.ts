export class AudioPlayer {
  private context?: AudioContext;
  private gain?: GainNode;
  private next = 0;
  private sequence = -1;
  private generation = -1;
  private sources = new Set<AudioBufferSourceNode>();
  enabled = false;
  async enable(enabled: boolean) {
    if (enabled) {
      this.context ??= new AudioContext();
      if (!this.gain) {
        this.gain = this.context.createGain();
        this.gain.connect(this.context.destination);
      }
      await this.context.resume();
    }
    this.enabled = enabled;
    if (!enabled) this.flush();
  }
  volume(value: number) { if (this.gain) this.gain.gain.value = Math.max(0, Math.min(1, value)); }
  flush() {
    for (const source of this.sources) { source.stop(); source.disconnect(); }
    this.sources.clear();
    this.next = 0;
    this.sequence = this.generation = -1;
  }
  accept(bytes: ArrayBuffer) {
    if (bytes.byteLength <= 20) throw new Error("AUDIO_INVALID");
    const data = new DataView(bytes);
    const channels = data.getUint16(16);
    const frames = (bytes.byteLength - 20) / (channels * 2);
    if (data.getUint32(0) !== 0x43444131 || data.getUint32(12) !== 48000 ||
        (channels !== 1 && channels !== 2) || data.getUint16(18) !== 16 ||
        !Number.isInteger(frames) || frames > 48000 * .12) throw new Error("AUDIO_INVALID");
    if (!this.enabled || !this.context || !this.gain || this.context.state !== "running") return;
    const generation = data.getUint32(4), sequence = data.getUint32(8);
    if (generation < this.generation || (generation === this.generation && sequence <= this.sequence)) return;
    const now = this.context.currentTime;
    if (generation !== this.generation || this.next > now + .25 || sequence !== this.sequence + 1) this.flush();
    this.generation = generation;
    this.sequence = sequence;
    const buffer = this.context.createBuffer(channels, frames, 48000);
    for (let channel = 0; channel < channels; channel++) {
      const samples = buffer.getChannelData(channel);
      for (let index = 0; index < frames; index++)
        samples[index] = data.getInt16(20 + (index * channels + channel) * 2, true) / 32768;
    }
    const source = this.context.createBufferSource();
    source.buffer = buffer;
    source.connect(this.gain);
    source.onended = () => { source.disconnect(); this.sources.delete(source); };
    this.sources.add(source);
    this.next = Math.max(now + .03, this.next);
    source.start(this.next);
    this.next += buffer.duration;
  }
}
