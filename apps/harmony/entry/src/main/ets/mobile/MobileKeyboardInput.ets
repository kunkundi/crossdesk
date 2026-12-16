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
  private systemKeyboardShown: boolean = false;
  private wantsKeyboard: boolean = false;
  private preview: string = '';
  private raw: Map<number, number> = new Map();
  private local: Set<number> = new Set();

  private commit: (text: string) => void;
  private stroke: (code: number) => void;
  private physical: (code: number, down: boolean) => void;
  private dismissed: () => void;

  constructor(commit: (text: string) => void, stroke: (code: number) => void, physical: (code: number, down: boolean) => void,
      dismissed: () => void) {
    this.commit = commit;
    this.stroke = stroke;
    this.physical = physical;
    this.dismissed = dismissed;
  }

  focus(enabled: boolean): void {
    if (this.enabled === enabled) return;
    this.enabled = enabled;
    this.systemKeyboardShown = false;
    if (!enabled) this.wantsKeyboard = false;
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
      this.editor.off('sendKeyboardStatus');
      this.editor.on('sendKeyboardStatus', (status: inputMethod.KeyboardStatus) => {
        if (!current()) return;
        const wasShown = this.systemKeyboardShown;
        this.systemKeyboardShown = status === inputMethod.KeyboardStatus.SHOW;
        if (wasShown && !this.systemKeyboardShown && this.wantsKeyboard) this.dismissed();
      });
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
        if (current() && this.preview) {
          this.preview = Array.from(this.preview).slice(0, Math.max(0, Array.from(this.preview).length - count)).join('');
          return;
        }
        if (current()) for (let i = 0; i < Math.min(count, 16384); i++) this.stroke(code);
      };
      this.editor.on('deleteLeft', (count: number) => erase(8, count));
      this.editor.on('deleteRight', (count: number) => erase(46, count));
      this.editor.on('sendFunctionKey', () => { if (current()) this.stroke(13); });
    }).catch((error: Error) => console.warn(`Remote keyboard focus: ${error.message}`));
  }

  show(): void {
    this.wantsKeyboard = true;
    const generation = this.generation;
    this.queue = this.queue.then(async () => {
      if (this.wantsKeyboard && this.enabled && this.attached && this.generation === generation)
        await this.editor.showTextInput();
    }).catch((error: Error) => console.warn(`Remote keyboard: ${error.message}`));
  }

  hide(): void {
    if (!this.wantsKeyboard) return;
    this.wantsKeyboard = false;
    // Detach before switching panels so a late IME commit cannot send a discarded candidate.
    if (this.enabled) { this.focus(false); this.focus(true); }
  }

  resetKeys(): void {
    new Set(this.raw.values()).forEach((code: number) => this.physical(code, false));
    this.raw.clear();
    this.local.clear();
  }

  shortcutHeld(): boolean {
    return this.raw.has(KeyCode.KEYCODE_CTRL_LEFT) || this.raw.has(KeyCode.KEYCODE_CTRL_RIGHT) ||
      this.raw.has(KeyCode.KEYCODE_META_LEFT) || this.raw.has(KeyCode.KEYCODE_META_RIGHT) ||
      this.raw.has(KeyCode.KEYCODE_ALT_LEFT);
  }

  private imeTypingKey(event: KeyEvent): number {
    const code = event.keyCode;
    const ch = event.unicode ?? 0;
    if (code === KeyCode.KEYCODE_SPACE) return code;
    if (ch >= 65 && ch <= 90) return KeyCode.KEYCODE_A + ch - 65;
    if (ch >= 97 && ch <= 122) return KeyCode.KEYCODE_A + ch - 97;
    if (!ch && code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_Z) return code;

    // ArkUI can omit Unicode before the IME. When present, only forward a
    // punctuation key if the remote key and Shift would produce that symbol.
    const shift = this.raw.has(KeyCode.KEYCODE_SHIFT_LEFT) || this.raw.has(KeyCode.KEYCODE_SHIFT_RIGHT) ||
      event.getModifierKeyState?.(['Shift']);
    if (ch >= 48 && ch <= 57 && !shift) return KeyCode.KEYCODE_0 + ch - 48;
    let expected = 0;
    if (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_9) {
      expected = (shift ? ')!@#$%^&*(' : '0123456789').charCodeAt(code - KeyCode.KEYCODE_0);
    } else if (code === KeyCode.KEYCODE_COMMA || code === KeyCode.KEYCODE_PERIOD) {
      expected = (shift ? '<>' : ',.').charCodeAt(code - KeyCode.KEYCODE_COMMA);
    } else if (code >= KeyCode.KEYCODE_GRAVE && code <= KeyCode.KEYCODE_SLASH) {
      expected = (shift ? '~_+{}|:"?' : "`-=[]\\;'/").charCodeAt(code - KeyCode.KEYCODE_GRAVE);
    }
    return expected !== 0 && (!ch || ch === expected) ? code : 0;
  }

  private forwardKey(code: number, target: number, down: boolean): void {
    if (down) this.raw.set(code, target);
    else this.raw.delete(code);
    if (down || !Array.from(this.raw.values()).includes(target)) this.physical(target, down);
  }

  static swapCtrlCmd(code: number): number {
    switch (code) {
      case KeyCode.KEYCODE_CTRL_LEFT: return KeyCode.KEYCODE_META_LEFT;
      case KeyCode.KEYCODE_CTRL_RIGHT: return KeyCode.KEYCODE_META_RIGHT;
      case KeyCode.KEYCODE_META_LEFT: return KeyCode.KEYCODE_CTRL_LEFT;
      case KeyCode.KEYCODE_META_RIGHT: return KeyCode.KEYCODE_CTRL_RIGHT;
      default: return code;
    }
  }

  static modifiers(event: KeyEvent): number {
    return (event.getModifierKeyState?.(['Ctrl']) ? 1 : 0) | (event.getModifierKeyState?.(['Shift']) ? 2 : 0) |
      (event.getModifierKeyState?.(['Alt']) ? 4 : 0) | (event.metaKey === 1 ? 8 : 0);
  }

  preIme(event: KeyEvent, preferImeKeys: boolean, swapCtrlCmd: boolean = false, mapped: number[] = [],
    shortcuts: number[] = []): boolean {
    if (!this.enabled || event.keyCode === KeyCode.KEYCODE_BACK ||
        (event.type !== KeyType.Down && event.type !== KeyType.Up)) return false;
    const code = event.keyCode;
    const down = event.type === KeyType.Down;
    const held = this.raw.get(code);
    if (held !== undefined) {
      this.forwardKey(code, held, down);
      return true;
    }
    if (this.local.has(code)) {
      if (!down) this.local.delete(code);
      return false;
    }
    if (!this.preview && mapped.length && (mapped.includes(code) || shortcuts.some((vk: number) => this.raw.has(vk)) ||
        mapped.includes(code | (MobileKeyboardInput.modifiers(event) << 16)))) {
      this.forwardKey(code, code, down);
      return true;
    }
    const printable = (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_POUND) ||
      (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_PERIOD) || code === KeyCode.KEYCODE_SPACE ||
      (code >= KeyCode.KEYCODE_GRAVE && code <= KeyCode.KEYCODE_PLUS) || code === KeyCode.KEYCODE_102ND ||
      code === KeyCode.KEYCODE_RO || code === KeyCode.KEYCODE_YEN;
    const editing = this.preview.length > 0 && (code === KeyCode.KEYCODE_DEL || code === KeyCode.KEYCODE_ENTER ||
      code === KeyCode.KEYCODE_ESCAPE || (code >= KeyCode.KEYCODE_DPAD_UP && code <= KeyCode.KEYCODE_DPAD_RIGHT));
    if ((printable || editing) && !this.shortcutHeld() &&
        !event.getModifierKeyState?.(['Ctrl']) && event.metaKey !== 1 &&
        (!event.getModifierKeyState?.(['Alt']) || this.raw.has(KeyCode.KEYCODE_ALT_RIGHT))) {
      // Let the remote IME compose hardware input. AltGr and an active local
      // composition still belong to the HarmonyOS input method.
      const hardware = event.keySource === KeySource.Keyboard && event.deviceId >= 0;
      if (down && preferImeKeys && (!this.systemKeyboardShown || hardware) && !this.preview && !this.raw.has(KeyCode.KEYCODE_ALT_RIGHT) &&
          !event.getModifierKeyState?.(['Alt'])) {
        const target = this.imeTypingKey(event);
        if (target) {
          this.forwardKey(code, target, true);
          return true;
        }
      }
      if (down) this.local.add(code);
      return false;
    }
    this.forwardKey(code, swapCtrlCmd ? MobileKeyboardInput.swapCtrlCmd(code) : code, down);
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
        this.forwardKey(event.keyCode, event.keyCode, true);
      }
    } else if (event.type === KeyType.Up && this.raw.has(event.keyCode)) {
      this.forwardKey(event.keyCode, this.raw.get(event.keyCode) ?? event.keyCode, false);
    }
    return true;
  }
}
