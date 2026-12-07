import { inputMethod } from '@kit.IMEKit';
import { KeyCode } from '@kit.InputKit';

// The focused remote surface receives committed text through the device's input method.
// Keep the same owner for a physical key until release, even if a modifier changes first.
export class MobileKeyboardInput {
  private editor = inputMethod.getController();
  private queue: Promise<void> = Promise.resolve();
  private generation: number = 0;
  private enabled: boolean = false;
  private attached: boolean = false;
  private preview: string = '';
  private raw: Set<number> = new Set();
  private local: Set<number> = new Set();

  private commit: (text: string) => void;
  private stroke: (code: number) => void;
  private physical: (code: number, down: boolean) => void;

  constructor(commit: (text: string) => void, stroke: (code: number) => void, physical: (code: number, down: boolean) => void) {
    this.commit = commit;
    this.stroke = stroke;
    this.physical = physical;
  }

  focus(enabled: boolean): void {
    if (this.enabled === enabled) return;
    this.enabled = enabled;
    this.preview = '';
    this.resetKeys();
    const generation = ++this.generation;
    this.queue = this.queue.then(async () => {
      if (this.attached) {
        this.attached = false;
        await this.editor.detach();
      }
      if (!this.enabled || generation !== this.generation) return;
      await this.editor.attach(false, { inputAttribute: { textInputType: inputMethod.TextInputType.TEXT,
        enterKeyType: inputMethod.EnterKeyType.DONE, consumeKeyEvents: true } });
      this.attached = true;
      if (!this.enabled || generation !== this.generation) return;
      const current = (): boolean => this.enabled && this.generation === generation;
      this.editor.off('insertText'); this.editor.off('setPreviewText'); this.editor.off('finishTextPreview');
      this.editor.off('deleteLeft'); this.editor.off('deleteRight'); this.editor.off('sendFunctionKey');
      this.editor.on('insertText', (value: string) => {
        if (current()) { this.preview = ''; this.commit(value); }
      });
      this.editor.on('setPreviewText', (value: string, _range: inputMethod.Range) => {
        if (current()) this.preview = value;
      });
      this.editor.on('finishTextPreview', () => {
        if (current() && this.preview) { const text = this.preview; this.preview = ''; this.commit(text); }
      });
      const erase = (code: number, count: number): void => {
        if (current()) for (let i = 0; i < Math.min(count, 16384); i++) this.stroke(code);
      };
      this.editor.on('deleteLeft', (count: number) => erase(8, count));
      this.editor.on('deleteRight', (count: number) => erase(46, count));
      this.editor.on('sendFunctionKey', () => { if (current()) this.stroke(13); });
    }).catch((error: Error) => console.warn(`Remote keyboard focus: ${error.message}`));
  }

  show(): void {
    this.queue.then(async () => {
      if (this.enabled && this.attached) await this.editor.showTextInput();
    }).catch((error: Error) => console.warn(`Remote keyboard: ${error.message}`));
  }

  resetKeys(): void {
    this.raw.forEach((code: number) => this.physical(code, false));
    this.raw.clear();
    this.local.clear();
  }

  shortcutHeld(): boolean {
    return this.raw.has(KeyCode.KEYCODE_CTRL_LEFT) || this.raw.has(KeyCode.KEYCODE_CTRL_RIGHT) ||
      this.raw.has(KeyCode.KEYCODE_META_LEFT) || this.raw.has(KeyCode.KEYCODE_META_RIGHT) ||
      this.raw.has(KeyCode.KEYCODE_ALT_LEFT);
  }

  preIme(event: KeyEvent): boolean {
    if (!this.enabled || event.keyCode === KeyCode.KEYCODE_BACK ||
        (event.type !== KeyType.Down && event.type !== KeyType.Up)) return false;
    const code = event.keyCode;
    const down = event.type === KeyType.Down;
    if (this.local.has(code)) {
      if (!down) this.local.delete(code);
      return false;
    }
    const printable = (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_POUND) ||
      (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_PERIOD) || code === KeyCode.KEYCODE_SPACE ||
      (code >= KeyCode.KEYCODE_GRAVE && code <= KeyCode.KEYCODE_PLUS) || code === KeyCode.KEYCODE_102ND ||
      code === KeyCode.KEYCODE_RO || code === KeyCode.KEYCODE_YEN;
    const editing = this.preview.length > 0 && (code === KeyCode.KEYCODE_DEL || code === KeyCode.KEYCODE_ENTER ||
      code === KeyCode.KEYCODE_ESCAPE || (code >= KeyCode.KEYCODE_DPAD_UP && code <= KeyCode.KEYCODE_DPAD_RIGHT));
    if (!this.raw.has(code) && (printable || editing) && !this.shortcutHeld() &&
        !event.getModifierKeyState?.(['Ctrl']) && event.metaKey !== 1 &&
        (!event.getModifierKeyState?.(['Alt']) || this.raw.has(KeyCode.KEYCODE_ALT_RIGHT))) {
      if (down) this.local.add(code);
      return false;
    }
    if (down) this.raw.add(code); else this.raw.delete(code);
    this.physical(code, down);
    return true;
  }

  // An IME can decline a printable event (for example with direct Latin input).
  // ArkUI supplies its layout-resolved Unicode value for those events.
  unconsumed(event: KeyEvent): boolean {
    if (!this.enabled) return false;
    const value = event.keyCode === KeyCode.KEYCODE_SPACE ? 32 : (event.unicode ?? 0);
    if (event.type === KeyType.Down) {
      if (value >= 32 && value !== 127 && value <= 0x10ffff) {
        this.commit(String.fromCodePoint(value));
      } else {
        // Some devices supply only a key code when their IME declines the event.
        this.local.delete(event.keyCode);
        this.raw.add(event.keyCode);
        this.physical(event.keyCode, true);
      }
    } else if (event.type === KeyType.Up && this.raw.delete(event.keyCode)) {
      this.physical(event.keyCode, false);
    }
    return true;
  }
}
