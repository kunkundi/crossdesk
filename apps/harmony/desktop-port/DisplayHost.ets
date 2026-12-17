import { display, window } from '@kit.ArkUI';

export interface DesktopDisplay {
  id: number;
  name: string;
  primary: boolean;
  x: number;
  y: number;
  width: number;
  height: number;
  density: number;
  usableX: number;
  usableY: number;
  usableWidth: number;
  usableHeight: number;
}

export class DisplayHost {
  private static revision: number = 0;
  private static observed: Map<number, display.Display> = new Map();

  static screen(target: window.Window): display.Display {
    return display.getDisplayByIdSync(target.getWindowProperties().displayId ?? display.getDefaultDisplaySync().id);
  }

  // A foldable can enumerate a separate panel that has no position on the
  // desktop. Only the primary and extended displays share global coordinates.
  private static origin(screen: display.Display, primary: number): display.Position | undefined {
    if (screen.id === primary) return { x: 0, y: 0 };
    const mode = screen.sourceMode;
    if (mode !== undefined && mode !== display.DisplaySourceMode.MAIN &&
      mode !== display.DisplaySourceMode.EXTEND) return undefined;
    try {
      return display.convertRelativeToGlobalCoordinate({ displayId: screen.id, position: { x: 0, y: 0 } });
    } catch (error) {
      // The display may have changed mode or disconnected during enumeration.
      console.warn(`Slint skipping display ${screen.id}: ${error.message}`);
      return undefined;
    }
  }

  static global(target: window.Window): display.Position {
    const rect = target.getWindowProperties().windowRect;
    const origin = DisplayHost.origin(DisplayHost.screen(target), display.getDefaultDisplaySync().id);
    return { x: rect.left + (origin?.x ?? 0), y: rect.top + (origin?.y ?? 0) };
  }

  static async move(target: window.Window, x: number, y: number): Promise<void> {
    const position: display.Position = { x: Math.round(x), y: Math.round(y) };
    let point: display.RelativePosition;
    try { point = display.convertGlobalToRelativeCoordinate(position); }
    catch (error) {
      console.warn(`Slint using local window coordinates: ${error.message}`);
      await target.moveWindowToAsync(position.x, position.y);
      return;
    }
    await target.moveWindowToAsync(point.position.x, point.position.y, { displayId: point.displayId });
  }

  static async snapshot(): Promise<DesktopDisplay[]> {
    const main = display.getDefaultDisplaySync();
    const primary = main.id;
    const screens: display.Display[] = [main];
    try {
      for (const screen of await display.getAllDisplays()) {
        if (screen.id !== primary) screens.push(screen);
      }
    } catch (error) { console.warn(`Slint using primary display only: ${error.message}`); }
    const result: DesktopDisplay[] = [];
    for (const screen of screens) {
      const origin = DisplayHost.origin(screen, primary);
      if (!origin) continue;
      let area: display.Rect = { left: 0, top: 0, width: screen.width, height: screen.height };
      try { area = await screen.getAvailableArea(); }
      catch (error) { console.warn(`Slint available display area: ${error.message}`); }
      result.push({ id: screen.id, name: screen.name, primary: screen.id === primary,
        x: origin.x, y: origin.y, width: screen.width, height: screen.height, density: screen.densityPixels,
        usableX: origin.x + area.left, usableY: origin.y + area.top,
        usableWidth: area.width, usableHeight: area.height });
    }
    return result;
  }

  static observe(changed: (screens: DesktopDisplay[]) => void): void {
    const refresh = async (): Promise<void> => {
      const revision = ++DisplayHost.revision;
      try {
        const screens = await DisplayHost.snapshot();
        if (revision !== DisplayHost.revision) return;
        DisplayHost.observed.forEach((screen: display.Display, id: number) => {
          if (!screens.some((item: DesktopDisplay) => item.id === id)) {
            try { screen.off('availableAreaChange'); } catch (_) {}
            DisplayHost.observed.delete(id);
          }
        });
        screens.forEach((item: DesktopDisplay) => {
          if (DisplayHost.observed.has(item.id)) return;
          const screen = display.getDisplayByIdSync(item.id);
          try { screen.on('availableAreaChange', () => { refresh(); }); }
          catch (error) { console.warn(`Slint display area events: ${error.message}`); }
          DisplayHost.observed.set(item.id, screen);
        });
        changed(screens);
      } catch (error) { console.warn(`Slint display refresh: ${error.message}`); }
    };
    display.on('add', () => { refresh(); });
    display.on('remove', () => { refresh(); });
    display.on('change', () => { refresh(); });
    refresh();
  }
}
