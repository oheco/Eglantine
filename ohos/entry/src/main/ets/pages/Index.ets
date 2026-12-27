import { common } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { preferences } from '@kit.ArkData';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { KeyCode } from '@kit.InputKit';
import host, { WindowKeyboard } from 'libeglantine_host.so';

const WAITING: number = 1;
const INK: string = '#111214';
const PANEL: string = '#191A1E';
const RAIL: string = '#1F2025';
const LINE: string = '#303137';
const WHITE: string = '#F7F6F4';
const DIM: string = '#A8A9B2';
const JADE: string = '#80E2C2';
const ROSE: string = '#FF97AA';
const DARK_JADE: string = '#0B2C23';
const SCALES: string[] = ['0.5×', '0.75×', '1×', '720p', '1080p', '1440p', '4K (2160p)'];
const FRAME_LIMITS: string[] = ['不限', '30 帧', '60 帧'];
const CPU_MODES: string[] = ['兼容', '快速映射', '原生 NCE'];
const CPU_STATUS: string[] = ['准备中', 'JIT', 'JIT + Fastmem', 'ARM64 NCE'];
const DEFAULT_KEYS: number[] = [
  KeyCode.KEYCODE_W, KeyCode.KEYCODE_A, KeyCode.KEYCODE_S, KeyCode.KEYCODE_D,
  KeyCode.KEYCODE_I, KeyCode.KEYCODE_J, KeyCode.KEYCODE_K, KeyCode.KEYCODE_L,
  KeyCode.KEYCODE_DPAD_UP, KeyCode.KEYCODE_DPAD_LEFT, KeyCode.KEYCODE_DPAD_DOWN, KeyCode.KEYCODE_DPAD_RIGHT,
  KeyCode.KEYCODE_H, KeyCode.KEYCODE_G, KeyCode.KEYCODE_T, KeyCode.KEYCODE_F,
  KeyCode.KEYCODE_Q, KeyCode.KEYCODE_E, KeyCode.KEYCODE_U, KeyCode.KEYCODE_O,
  KeyCode.KEYCODE_Z, KeyCode.KEYCODE_N, KeyCode.KEYCODE_EQUALS, KeyCode.KEYCODE_MINUS, KeyCode.KEYCODE_SPACE
];
const CONTROL_NAMES: string[] = [
  '上', '左', '下', '右', '上', '左', '下', '右', '上', '左', '下', '右',
  'A', 'B', 'X', 'Y', 'L', 'ZL', 'R', 'ZR', 'L3', 'R3', '+', '−', '慢走'
];

function keyName(code: number): string {
  if (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_Z) {
    return String.fromCharCode(65 + code - KeyCode.KEYCODE_A);
  }
  if (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_9) {
    return `${code - KeyCode.KEYCODE_0}`;
  }
  if (code >= KeyCode.KEYCODE_NUMPAD_0 && code <= KeyCode.KEYCODE_NUMPAD_9) {
    return `Num${code - KeyCode.KEYCODE_NUMPAD_0}`;
  }
  if (code >= KeyCode.KEYCODE_F1 && code <= KeyCode.KEYCODE_F12) {
    return `F${code - KeyCode.KEYCODE_F1 + 1}`;
  }
  switch (code) {
    case KeyCode.KEYCODE_DPAD_UP: return '↑';
    case KeyCode.KEYCODE_DPAD_LEFT: return '←';
    case KeyCode.KEYCODE_DPAD_DOWN: return '↓';
    case KeyCode.KEYCODE_DPAD_RIGHT: return '→';
    case KeyCode.KEYCODE_SPACE: return '空格';
    case KeyCode.KEYCODE_ENTER: return '回车';
    case KeyCode.KEYCODE_DEL: return '退格';
    case KeyCode.KEYCODE_EQUALS: return '=';
    case KeyCode.KEYCODE_MINUS: return '-';
    case KeyCode.KEYCODE_GRAVE: return '`';
    case KeyCode.KEYCODE_LEFT_BRACKET: return '[';
    case KeyCode.KEYCODE_RIGHT_BRACKET: return ']';
    case KeyCode.KEYCODE_BACKSLASH: return '\\';
    case KeyCode.KEYCODE_SEMICOLON: return ';';
    case KeyCode.KEYCODE_APOSTROPHE: return "'";
    case KeyCode.KEYCODE_COMMA: return ',';
    case KeyCode.KEYCODE_PERIOD: return '.';
    case KeyCode.KEYCODE_SLASH: return '/';
    case KeyCode.KEYCODE_SHIFT_LEFT: return '左 Shift';
    case KeyCode.KEYCODE_SHIFT_RIGHT: return '右 Shift';
    default: return '';
  }
}

function savedKeys(value: string): number[] {
  if (value.length > 160) {
    return DEFAULT_KEYS.slice();
  }
  const keys = value.split(',').map((key: string) => Number(key));
  if (keys.length !== DEFAULT_KEYS.length || new Set<number>(keys).size !== keys.length ||
    !keys.every((code: number) => Number.isInteger(code) && keyName(code) !== '')) {
    return DEFAULT_KEYS.slice();
  }
  return keys;
}

enum Page {
  Library,
  Settings,
  Diagnostic,
  Player
}

enum StartupStage {
  Idle,
  Checking,
  Loading,
  Cache,
  Running,
  Ready
}

function startupText(stage: number): string {
  switch (stage) {
    case StartupStage.Checking: return '正在检查游戏文件';
    case StartupStage.Loading: return '正在载入游戏';
    case StartupStage.Cache: return '正在加载着色器缓存';
    case StartupStage.Running: return '正在等待游戏画面';
    default: return '正在准备游戏窗口';
  }
}

interface Game {
  id: string;
  title: string;
  format: string;
  nx2: boolean;
  size: number;
  icon: string;
}

interface LibraryResult {
  code: number;
  message: string;
  games: Game[];
  id: string;
}

const NO_GAME: Game = { id: '', title: '', format: '', nx2: false, size: 0, icon: '' };
const DEMO: Game = { id: 'demo', title: '星潮', format: 'NRO', nx2: false, size: 0, icon: '' };

function sizeText(bytes: number): string {
  if (bytes >= 1073741824) {
    return `${(bytes / 1073741824).toFixed(2)} GiB`;
  }
  return bytes >= 1048576 ? `${(bytes / 1048576).toFixed(1)} MiB` : `${Math.ceil(bytes / 1024)} KiB`;
}

function iconUri(path: string): string {
  try {
    return path.startsWith('/') ? fileUri.getUriFromPath(path) : '';
  } catch (error) {
    return '';
  }
}

function memoryError(code: number): string {
  if (code === -107) {
    return '无法分配 JIT 代码页';
  }
  if (code < -3000) {
    return `无法重写 JIT 代码页 · errno ${-3000 - code}`;
  }
  if (code < -2000) {
    return `无法执行 JIT 代码页 · errno ${-2000 - code}`;
  }
  return '';
}

function clockText(code: number): string {
  switch (code) {
    case 0: return 'NX2 启动通过 · 31.25 MHz';
    case 1: return '无法访问应用目录';
    case 2: return '无法创建测试程序';
    case 3: return '网络模块初始化失败';
    case 4: return '核心载入失败';
    case 5: return '等待客体退出超时';
    case 6: return '客体时钟或内存布局不符';
    case 7: return '测试已取消';
    case 8: return '模拟器正在运行';
    case 10: return '一号手柄输入异常';
    case 12: return 'OHAudio 输出验证失败';
    case 13: return '核心帧缓冲或窗口提交失败';
    case 14: return '自制程序格式无效或不支持';
    case 15: return '游戏文件不存在，请重新导入';
    case 16: return '游戏加载失败，请检查文件是否完整';
    case 19: return '处理器执行异常，请切换到兼容模式';
    case 124: return '已达到 5 分钟运行上限';
    case -105: return '无法加载核心库';
    case -106: return '核心接口版本不匹配';
    default: return memoryError(code) || `启动失败 · ${code}`;
  }
}

function resultText(code: number): string {
  switch (code) {
    case WAITING: return '等待窗口就绪';
    case 0: return 'ARM64 执行通过，测试帧已提交';
    case -1: return '窗口尺寸无效';
    case -2: return 'Vulkan 初始化失败';
    case -3: return '无法创建 Vulkan 表面';
    case -4: return '设备不支持窗口呈现';
    case -5: return '设备或交换链创建失败';
    case -6: return '测试帧绘制失败';
    case -7: return '等待图形设备超时';
    case -8: return '测试帧呈现失败';
    case -9: return '渲染库内部异常';
    case -10: return 'ARM64 客户程序执行失败';
    case -101: return '渲染库未连接';
    case -102: return '渲染库接口不兼容';
    case -103: return '无法获取原生窗口';
    case -104: return '渲染任务未完成';
    default: return memoryError(code) || '渲染失败';
  }
}

class PreviewSurface extends XComponentController {
  private update: (id: string, width: number, height: number) => void;

  constructor(update: (id: string, width: number, height: number) => void) {
    super();
    this.update = update;
  }

  onSurfaceCreated(id: string): void {
    this.onSurfaceChanged(id, this.getXComponentSurfaceRect());
  }

  onSurfaceChanged(id: string, rect: SurfaceRect): void {
    this.update(id, Math.round(rect.surfaceWidth), Math.round(rect.surfaceHeight));
  }

  onSurfaceDestroyed(id: string): void {
    this.update('', 0, 0);
  }
}

@Entry
@Component
struct Index {
  @State private page: Page = Page.Library;
  @State private compact: boolean = false;
  @State private narrow: boolean = false;
  @State private shortWindow: boolean = false;
  @State private expanded: boolean = false;
  @State private games: Game[] = [];
  @State private selected: Game = NO_GAME;
  @State private query: string = '';
  @State private libraryError: string = '';
  @State private operation: string = '';
  @State private volume: number = 80;
  @State private linear: boolean = false;
  @State private docked: boolean = false;
  @State private multicore: boolean = true;
  @State private cpuMode: number = 0;
  @State private execution: number = 0;
  private confirming: boolean = false;
  @State private resolution: number = 1;
  @State private lastScale: number = 1;
  @State private frameLimit: number = 0;
  @State private shaderCache: boolean = true;
  @State private asyncShaders: boolean = true;
  @State private parallelGraphics: boolean = false;
  @State private gameState: number = 0;
  @State private stopping: boolean = false;
  @State private fps: string = '–';
  @State private startupStage: number = StartupStage.Idle;
  @State private startupHidden: boolean = false;
  @State private startupSeconds: number = 0;
  @State private shaderDone: number = 0;
  @State private shaderTotal: number = 0;
  private startupTime: number = 0;
  private startupSample: number = 0;
  private store?: preferences.Preferences;
  private disposed: boolean = false;
  private statsTimer: number = -1;
  private sampleTime: number = 0;
  private sampleFrame: number = 0;
  private pauseRequested: boolean = false;
  @State private extent: string = '';
  @State private result: number = WAITING;
  @State private busy: boolean = false;
  @State private clockRunning: boolean = false;
  @State private picking: boolean = false;
  @State private guestRunning: boolean = false;
  @State private guestLabel: string = '';
  @State private statusError: boolean = false;
  @State private clockResult: string = '';
  @State private submitted: number = 0;
  @State private heldKeys: number = 0;
  @State private bindings: number[] = DEFAULT_KEYS.slice();
  @State private bindingIndex: number = -1;
  private capturedKey: number = -1;
  private playerKeys: Set<number> = new Set<number>();
  private keyboard: WindowKeyboard = host.createKeyboard();
  private mainWindow?: window.Window;
  private windowFocused: boolean = false;
  private surfaceFocused: boolean = false;
  private surfaceId: string = '';
  private widthPx: number = 0;
  private heightPx: number = 0;
  private generation: number = 0;
  private timer: number = -1;
  private visiblePage: boolean = false;
  private surface: PreviewSurface = new PreviewSurface((id: string, width: number, height: number) => {
    const changed = this.surfaceId !== id;
    if (changed) {
      this.releaseKeys();
    }
    this.surfaceId = id;
    this.widthPx = width;
    this.heightPx = height;
    this.extent = id && width > 0 && height > 0 ? `${width} × ${height} px` : '';
    this.syncKeyboard();
    if (this.page === Page.Player) {
      if (this.busy && changed) {
        this.stopGame();
      } else if (this.extent.length > 0) {
        if (this.busy) {
          this.keyboard.resize(width, height);
        } else {
          this.startGame();
        }
      } else {
        this.suspendGame();
      }
    } else if (this.page === Page.Diagnostic) {
      this.schedule();
    }
  });

  private windowEvent = (event: window.WindowEventType): void => {
    this.windowFocused = (event === window.WindowEventType.WINDOW_ACTIVE ||
      event === window.WindowEventType.WINDOW_SHOWN) && this.isWindowFocused();
    if (!this.windowFocused) {
      this.cancelBinding();
    }
    this.syncKeyboard();
    if (this.page === Page.Player) {
      if (this.windowFocused) {
        if (this.busy) {
          this.startStats();
        } else {
          this.startGame();
        }
      } else {
        this.suspendGame();
      }
    }
  };

  aboutToAppear(): void {
    this.disposed = false;
    this.loadSettings();
    if (host.hasCore) {
      this.library('list');
    } else {
      this.libraryError = '未连接模拟器核心';
    }
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const mainWindow = context.windowStage.getMainWindowSync();
      mainWindow.on('windowEvent', this.windowEvent);
      this.mainWindow = mainWindow;
    } catch (error) {
      this.mainWindow = undefined;
    }
  }

  onPageShow(): void {
    this.visiblePage = true;
    this.windowFocused = this.isWindowFocused();
    this.syncKeyboard();
    if (this.page === Page.Diagnostic) {
      this.schedule();
    } else if (this.page === Page.Player && this.windowFocused) {
      if (this.busy) {
        this.startStats();
      } else {
        this.startGame();
      }
    }
  }

  onPageHide(): void {
    this.visiblePage = false;
    this.cancelBinding();
    this.releaseKeys();
    if (this.page === Page.Player) {
      this.suspendGame();
    } else {
      this.cancel();
    }
  }

  aboutToDisappear(): void {
    this.disposed = true;
    this.onPageHide();
    this.stopStats();
    clearTimeout(this.timer);
    if (this.page === Page.Player && this.busy) {
      this.keyboard.cancelClock();
    }
    const mainWindow = this.mainWindow;
    this.mainWindow = undefined;
    try {
      mainWindow?.off('windowEvent', this.windowEvent);
    } catch (error) {
      this.windowFocused = false;
    }
  }

  private isWindowFocused(): boolean {
    try {
      return this.mainWindow !== undefined && this.mainWindow.isWindowShowing() && this.mainWindow.isFocused();
    } catch (error) {
      return false;
    }
  }

  private releaseKeys(): void {
    this.keyboard.setFocused(false);
    this.playerKeys.clear();
    this.heldKeys = 0;
  }

  private syncKeyboard(): boolean {
    if (!this.visiblePage || !this.surfaceFocused || !this.windowFocused || !this.extent.length ||
      (this.page === Page.Player && (this.gameState !== 2 || this.pauseRequested || this.stopping))) {
      this.releaseKeys();
      return false;
    }
    this.keyboard.setFocused(true);
    return true;
  }

  private shortcut(event: KeyEvent): boolean {
    return event.metaKey === 1 || event.getModifierKeyState?.(['Ctrl']) === true ||
      event.getModifierKeyState?.(['Alt']) === true;
  }

  private cancelBinding(): void {
    this.bindingIndex = -1;
    this.capturedKey = -1;
  }

  private editBinding(index: number): void {
    if (this.bindingIndex === index) {
      this.cancelBinding();
      return;
    }
    this.capturedKey = -1;
    this.bindingIndex = index;
    this.focusControl(`key-bind-${index}`);
  }

  private resetBindings(): void {
    this.cancelBinding();
    this.bindings = DEFAULT_KEYS.slice();
    this.saveSettings();
  }

  private captureBinding(event: KeyEvent): boolean {
    if (this.page !== Page.Settings || (this.bindingIndex < 0 && this.capturedKey < 0)) {
      return false;
    }
    if (event.type === KeyType.CANCEL || !this.visiblePage || !this.isWindowFocused()) {
      this.cancelBinding();
      return false;
    }
    if (event.keySource !== KeySource.Keyboard) {
      return false;
    }
    const key = event.keyCode;
    if (key === this.capturedKey) {
      if (event.type === KeyType.Up) {
        this.capturedKey = -1;
      }
      return true;
    }
    const index = this.bindingIndex;
    if (index < 0 || event.type !== KeyType.Down || this.shortcut(event) || key === KeyCode.KEYCODE_TAB) {
      return false;
    }
    this.capturedKey = key;
    if (key === KeyCode.KEYCODE_ESCAPE) {
      this.bindingIndex = -1;
      return true;
    }
    if (!keyName(key)) {
      this.notify('此键不可用，请换一个键');
      return true;
    }
    this.bindingIndex = -1;
    const next = this.bindings.slice();
    const previous = next.indexOf(key);
    if (previous === index) {
      return true;
    }
    if (previous >= 0) {
      next[previous] = next[index];
      this.notify(`已交换 ${keyName(key)} 和 ${keyName(next[index])}`);
    }
    next[index] = key;
    this.bindings = next;
    this.saveSettings();
    return true;
  }

  private handleKey(event: KeyEvent): boolean {
    if (event.type === KeyType.CANCEL || !this.isWindowFocused()) {
      this.releaseKeys();
      return false;
    }
    if (event.keySource !== KeySource.Keyboard) {
      return false;
    }
    if (this.page === Page.Player && event.keyCode === KeyCode.KEYCODE_ESCAPE) {
      if (event.type === KeyType.Up) {
        this.togglePause();
      }
      return true;
    }
    if (!this.syncKeyboard()) {
      return false;
    }
    const down = event.type === KeyType.Down;
    if (down && this.shortcut(event)) {
      return false;
    }
    let code = event.keyCode;
    if (this.page === Page.Player) {
      const index = this.bindings.indexOf(code);
      if (index < 0 || (!down && !this.playerKeys.has(code))) {
        return false;
      }
      if (down && this.playerKeys.has(code)) {
        return true;
      }
      code = DEFAULT_KEYS[index];
    }
    if (this.keyboard.keyEvent(code, down) === 0) {
      return false;
    }
    if (this.page === Page.Player) {
      if (down) {
        this.playerKeys.add(event.keyCode);
      } else {
        this.playerKeys.delete(event.keyCode);
      }
    }
    this.heldKeys = this.keyboard.pressedCount();
    return true;
  }

  private context(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  private notify(message: string): void {
    if (this.disposed || !this.visiblePage) {
      return;
    }
    try {
      this.getUIContext().getPromptAction().showToast({ message, duration: 2500 });
    } catch (error) {
      return;
    }
  }

  private focusControl(id: string): void {
    try {
      this.getUIContext().getFocusController().requestFocus(id);
    } catch (error) {
      this.releaseKeys();
    }
  }

  private loadSettings(): void {
    try {
      const store = preferences.getPreferencesSync(this.context(), { name: 'player' });
      this.store = store;
      const volume = store.getSync('volume', 80);
      if (typeof volume === 'number' && Number.isFinite(volume)) {
        this.volume = Math.max(0, Math.min(100, Math.round(volume)));
      }
      this.linear = store.getSync('linear', false) === true;
      this.docked = store.getSync('docked', false) === true;
      this.multicore = store.getSync('multicore', true) !== false;
      const cpuMode = store.getSync('cpuMode', 0);
      this.cpuMode = cpuMode === 1 || (cpuMode === 2 && this.multicore) ? cpuMode : 0;
      const resolution = store.getSync('resolution', 1);
      this.resolution = typeof resolution === 'number' && Number.isInteger(resolution) &&
        resolution >= 0 && resolution < SCALES.length ? resolution : 1;
      const lastScale = this.resolution < 3 ? this.resolution : store.getSync('lastScale', 1);
      this.lastScale = lastScale === 0 || lastScale === 2 ? lastScale : 1;
      const frameLimit = store.getSync('frameLimit', 0);
      this.frameLimit = frameLimit === 1 || frameLimit === 2 ? frameLimit : 0;
      const bindings = store.getSync('gameKeysV1', '');
      this.bindings = savedKeys(typeof bindings === 'string' ? bindings : '');
      this.shaderCache = store.getSync('shaderCache', true) !== false;
      this.asyncShaders = store.getSync('asyncShaders', true) !== false;
      this.parallelGraphics = store.getSync('parallelGraphics', false) === true;
    } catch (error) {
      this.store = undefined;
    }
  }

  private async saveSettings(): Promise<void> {
    try {
      const store = this.store;
      if (!store) {
        this.notify('无法保存设置，本次会话内有效');
        return;
      }
      store.putSync('volume', this.volume);
      store.putSync('linear', this.linear);
      store.putSync('docked', this.docked);
      store.putSync('multicore', this.multicore);
      store.putSync('cpuMode', this.cpuMode);
      store.putSync('resolution', this.resolution);
      store.putSync('lastScale', this.lastScale);
      store.putSync('frameLimit', this.frameLimit);
      store.putSync('gameKeysV1', this.bindings.join(','));
      store.putSync('shaderCache', this.shaderCache);
      store.putSync('asyncShaders', this.asyncShaders);
      store.putSync('parallelGraphics', this.parallelGraphics);
      await store.flush();
    } catch (error) {
      this.notify('无法保存设置，本次会话内有效');
    }
  }

  private renderSetting(): number {
    return this.selected.nx2 ? this.resolution : this.lastScale;
  }

  private performanceOptions(): number {
    const render = this.renderSetting();
    const size = render < 3 ? render << 3 : (render - 2) << 10;
    return (this.multicore ? 1 : 0) | (this.shaderCache ? 2 : 0) | (this.asyncShaders ? 4 : 0) |
      size | (this.parallelGraphics ? 32 : 0) | (this.cpuMode << 6) | (this.frameLimit << 8);
  }

  private matches(): Game[] {
    const needle = this.query.trim().toLowerCase();
    return this.games.filter((game: Game) => {
      const title = game.id === DEMO.id ? `${game.title} Star Tide` : game.title;
      return `${title} ${game.format} ${game.nx2 ? 'NX2' : 'NX'}`.toLowerCase().includes(needle);
    });
  }

  private search(value: string): void {
    this.query = value;
    const matches = this.matches();
    this.selected = matches.find((item: Game) => item.id === this.selected.id) ?? matches[0] ?? NO_GAME;
  }

  private async library(action: string, id: string = ''): Promise<void> {
    if (this.operation || this.page !== Page.Library || this.busy || !host.hasCore) {
      return;
    }
    this.operation = action;
    const files: fileIo.File[] = [];
    try {
      const context = this.context();
      if (action === 'add') {
        const options = new picker.DocumentSelectOptions();
        options.maxSelectNumber = 32;
        const uris = await new picker.DocumentViewPicker(context).select(options);
        if (!uris.length || this.disposed) {
          return;
        }
        if (uris.length > 32) {
          this.notify('一次最多选择 32 个文件');
          return;
        }
        for (const uri of uris) {
          files.push(await fileIo.open(uri, fileIo.OpenMode.READ_ONLY));
        }
      }
      if (this.disposed) {
        return;
      }
      const reply = await host.library(context.filesDir, action, id,
        files.map((file: fileIo.File) => file.name), files.map((file: fileIo.File) => file.fd));
      if (this.disposed) {
        return;
      }
      const result = JSON.parse(reply) as LibraryResult;
      const duplicate = action === 'add' && result.code === 17;
      if (result.code !== 0 && !duplicate) {
        const reason = result.message || clockText(result.code);
        if (action === 'list') {
          this.libraryError = reason;
        } else {
          this.notify(reason);
        }
        return;
      }
      this.libraryError = '';
      this.games = host.hasDemo ? [DEMO, ...result.games] : result.games;
      if (action === 'add') {
        this.query = '';
        this.selected = this.games.find((game: Game) => game.id === result.id) ?? NO_GAME;
        this.expanded = this.compact && this.selected.id.length > 0;
        this.notify(duplicate ? '该游戏已在库中' : '已加入游戏库');
      } else if (action === 'remove') {
        this.expanded = false;
        this.notify('已移除游戏，存档已保留');
      }
      this.search(this.query);
    } catch (error) {
      if (action === 'list') {
        this.libraryError = '无法读取游戏库';
      } else {
        this.notify(action === 'add' ? '导入失败，请检查文件是否可读' : '无法移除游戏');
      }
    } finally {
      for (const file of files) {
        try {
          await fileIo.close(file);
        } catch (error) {
          this.notify('无法关闭输入文件');
        }
      }
      this.operation = '';
    }
  }

  private async remove(): Promise<void> {
    const game = this.selected;
    if (this.operation || !game.id || game.id === DEMO.id) {
      return;
    }
    try {
      const choice = await this.getUIContext().getPromptAction().showDialog({
        title: '从游戏库移除？',
        message: `将删除《${game.title}》的本地副本，存档和原始文件不受影响。`,
        buttons: [{ text: '取消', color: '#80838E', primary: true }, { text: '移除', color: '#EC5069' }]
      });
      if (choice.index === 1 && !this.disposed && this.selected.id === game.id) {
        await this.library('remove', game.id);
      }
    } catch (error) {
      return;
    }
  }

  private goHome(): void {
    if (this.busy || this.picking) {
      return;
    }
    this.cancelBinding();
    this.cancel();
    this.stopStats();
    this.resetStartup();
    this.releaseKeys();
    this.surfaceFocused = false;
    this.surfaceId = '';
    this.extent = '';
    this.page = Page.Library;
  }

  onBackPress(): boolean {
    if (this.page === Page.Settings && this.bindingIndex >= 0) {
      this.cancelBinding();
    } else if (this.page === Page.Player) {
      this.stopGame();
    } else if (this.page !== Page.Library) {
      if (this.guestRunning || this.clockRunning) {
        this.keyboard.cancelClock();
      } else {
        this.goHome();
      }
    } else if (this.compact && this.expanded) {
      this.expanded = false;
    } else if (this.query.length > 0) {
      this.search('');
    } else {
      return this.operation.length > 0;
    }
    return true;
  }

  private async play(game: Game): Promise<void> {
    if (!host.hasCore || !game.id || this.operation || this.busy || this.confirming || this.page !== Page.Library) {
      return;
    }
    if (this.cpuMode === 2 && game.id !== DEMO.id) {
      this.confirming = true;
      try {
        const choice = await this.getUIContext().getPromptAction().showDialog({
          title: '使用实验性原生执行？',
          message: `《${game.title}》的 ARM64 指令将直接在应用进程中运行。仅在信任此程序时继续。`,
          buttons: [{ text: '取消', color: '#80838E', primary: true }, { text: '继续', color: '#25886A' }]
        });
        if (choice.index !== 1 || this.disposed || this.busy || this.operation || this.page !== Page.Library ||
          this.cpuMode !== 2 || !this.games.some((item: Game) => item.id === game.id)) {
          return;
        }
      } catch (error) {
        return;
      } finally {
        this.confirming = false;
      }
    }
    this.selected = game;
    this.resetStartup();
    this.stopping = false;
    this.gameState = 1;
    this.pauseRequested = false;
    this.windowFocused = this.isWindowFocused();
    this.page = Page.Player;
    this.timer = setTimeout(() => {
      if (this.page === Page.Player && !this.busy) {
        this.goHome();
        this.notify('无法打开游戏窗口');
      }
    }, 12000);
  }

  private async startGame(): Promise<void> {
    if (this.disposed || this.busy || this.page !== Page.Player || !this.visiblePage || !this.windowFocused ||
      !this.extent.length || this.stopping) {
      return;
    }
    clearTimeout(this.timer);
    this.busy = true;
    let code = -104;
    try {
      const context = this.context();
      const running = host.runGame(BigInt(this.surfaceId), this.widthPx, this.heightPx,
        context.filesDir, context.cacheDir, this.keyboard, this.selected.id, this.volume, this.docked, this.linear,
        this.performanceOptions());
      this.startStats();
      code = await running;
    } catch (error) {
      code = -104;
    } finally {
      this.stopStats();
      this.busy = false;
      this.gameState = 0;
      this.stopping = false;
      this.pauseRequested = false;
    }
    if (this.disposed) {
      return;
    }
    this.goHome();
    if (code !== 7) {
      this.notify(code === 0 ? `${this.selected.title} 已退出` :
        (code === 124 ? '已达到 24 小时运行上限' : clockText(code)));
    }
    if (code === 15) {
      this.library('list');
    }
  }

  private stopStats(): void {
    clearInterval(this.statsTimer);
    this.statsTimer = -1;
    this.fps = '–';
  }

  private resetStartup(): void {
    this.execution = 0;
    this.startupStage = StartupStage.Idle;
    this.startupHidden = false;
    this.startupTime = 0;
    this.startupSeconds = 0;
    this.shaderDone = 0;
    this.shaderTotal = 0;
  }

  private updateStartup(state: number, now: number): void {
    if (this.startupStage === StartupStage.Ready || !state) {
      return;
    }
    if (state !== 3 && !this.pauseRequested) {
      this.startupTime += Math.max(0, now - this.startupSample);
      this.startupSeconds = Math.floor(this.startupTime / 1000);
    }
    this.startupSample = now;
    this.execution = this.keyboard.executionMode();
    this.startupStage = this.keyboard.startupStage();
    if (this.startupStage === StartupStage.Cache) {
      this.shaderTotal = this.keyboard.shaderTotal();
      this.shaderDone = Math.min(this.shaderTotal, this.keyboard.shaderDone());
    }
    if (this.startupStage === StartupStage.Ready && state === 2 && !this.pauseRequested && !this.surfaceFocused) {
      this.focusControl('guest-window');
    }
  }

  private startStats(): void {
    if (this.disposed || this.statsTimer >= 0 || !this.visiblePage || !this.windowFocused || this.stopping) {
      return;
    }
    this.sampleFrame = this.keyboard.frameCount();
    this.sampleTime = Date.now();
    this.startupSample = this.sampleTime;
    this.updateStartup(this.gameState, this.sampleTime);
    this.statsTimer = setInterval(() => {
      const state = this.keyboard.gameState();
      const frames = this.keyboard.frameCount();
      const now = Date.now();
      this.updateStartup(state, now);
      if (state !== this.gameState) {
        this.gameState = state;
        this.sampleFrame = frames;
        this.sampleTime = now;
        this.fps = '–';
        if (state === 2 && !this.pauseRequested) {
          this.focusControl('guest-window');
        }
        this.syncKeyboard();
      } else if (state === 2 && now - this.sampleTime >= 900) {
        this.fps = (1000 * Math.max(0, frames - this.sampleFrame) / (now - this.sampleTime)).toFixed(1);
        this.sampleTime = now;
        this.sampleFrame = frames;
      }
    }, 250);
  }

  private suspendGame(): void {
    this.releaseKeys();
    if (this.busy && !this.stopping) {
      this.pauseRequested = true;
      this.keyboard.setPaused(true);
    }
    if (!this.visiblePage || !this.windowFocused) {
      this.stopStats();
    }
  }

  private togglePause(): void {
    if (!this.busy || this.stopping || !this.extent.length || !this.windowFocused) {
      return;
    }
    if (this.gameState === 3) {
      this.pauseRequested = false;
      this.keyboard.setPaused(false);
      this.focusControl('guest-window');
    } else if (this.gameState === 2) {
      this.suspendGame();
    }
  }

  private stopGame(): void {
    if (this.stopping) {
      return;
    }
    if (!this.busy) {
      this.goHome();
      return;
    }
    this.stopping = true;
    this.releaseKeys();
    this.stopStats();
    this.keyboard.cancelClock();
  }

  private cancel(): void {
    this.generation++;
    if (this.clockRunning || this.guestRunning) {
      this.keyboard.cancelClock();
    }
    clearTimeout(this.timer);
    this.timer = -1;
  }

  private schedule(): void {
    this.cancel();
    this.clockResult = '';
    this.statusError = false;
    this.result = WAITING;
    if (this.page === Page.Diagnostic && this.visiblePage && this.extent.length > 0 && !this.busy && !this.picking) {
      this.timer = setTimeout(() => this.test(), 150);
    }
  }

  private async openGuest(): Promise<void> {
    if (this.busy || this.picking || !this.visiblePage || !this.extent.length) {
      return;
    }
    this.cancel();
    this.picking = true;
    this.clockResult = '';
    this.statusError = false;
    const files: fileIo.File[] = [];
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const selection = new picker.DocumentViewPicker(context);
      const options = new picker.DocumentSelectOptions();
      options.maxSelectNumber = 2;
      const uris = await selection.select(options);
      if (!uris.length || !this.visiblePage || !this.extent.length) {
        return;
      }
      const request = this.generation;
      for (const uri of uris) {
        files.push(await fileIo.open(uri, fileIo.OpenMode.READ_ONLY));
      }
      if (request !== this.generation || !this.visiblePage || !this.extent.length) {
        return;
      }
      const pair = files.length === 2;
      const main = pair && files[0].name === 'main.npdm' ? 1 : 0;
      if (files.length > 2 || (pair && (files[main].name !== 'main' || files[1 - main].name !== 'main.npdm')) ||
          (!pair && !files[0].name.toLowerCase().endsWith('.nro'))) {
        this.statusError = true;
        this.clockResult = '需要一个 NRO 或配对的 main 和 main.npdm';
        return;
      }
      this.guestLabel = pair ? 'ExeFS' : files[0].name;
      this.busy = true;
      this.picking = false;
      this.guestRunning = true;
      this.focusControl('guest-window');
      const pending = host.runHomebrew(BigInt(this.surfaceId), this.widthPx, this.heightPx,
        context.filesDir, context.cacheDir, this.keyboard, files[main].fd, pair ? files[1 - main].fd : -1);
      const code = await pending;
      if (request !== this.generation) {
        return;
      }
      this.statusError = code !== 0 && code !== 7;
      this.clockResult = code === 0 ? `${this.guestLabel} 已退出` : (code === 7 ? '已停止' : clockText(code));
    } catch (error) {
      this.statusError = true;
      this.clockResult = '无法打开自制程序';
    } finally {
      for (const file of files) {
        try {
          await fileIo.close(file);
        } catch (error) {
          this.statusError = true;
          this.clockResult = '无法关闭输入文件';
        }
      }
      this.picking = false;
      this.busy = false;
      this.guestRunning = false;
      if (this.result === WAITING && !this.clockResult) {
        this.schedule();
      }
    }
  }

  private async test(clock: boolean = false): Promise<void> {
    if (this.page !== Page.Diagnostic || !this.visiblePage || this.busy || this.picking || !this.extent.length) {
      return;
    }
    this.cancel();
    const request = this.generation;
    this.busy = true;
    this.clockRunning = clock;
    this.statusError = false;
    this.clockResult = '';
    let code = -104;
    try {
      if (clock) {
        const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
        code = await host.runClock(BigInt(this.surfaceId), this.widthPx, this.heightPx,
          context.filesDir, context.cacheDir, this.keyboard);
      } else {
        code = await host.present(BigInt(this.surfaceId), this.widthPx, this.heightPx);
      }
    } catch (error) {
      code = -104;
    }
    this.busy = false;
    this.clockRunning = false;
    if (request !== this.generation) {
      this.schedule();
      return;
    }
    if (clock) {
      this.clockResult = clockText(code);
      this.statusError = code !== 0;
      if (code === 0) {
        this.submitted++;
      }
      return;
    }
    this.result = code;
    if (code === 0) {
      this.submitted++;
    }
  }

  @Builder
  brand() {
    Row({ space: 11 }) {
      Image($r('app.media.eglantine')).width(32).height(32).draggable(false)
      Text('Eglantine').fontSize(21).fontWeight(FontWeight.Bold).fontColor(WHITE)
    }
  }

  @Builder
  actionButton(name: string, label: string, symbol: Resource, width: number, ink: string,
    fill: string, enabled: () => boolean, action: () => void) {
    Stack({ alignContent: Alignment.Start }) {
      Button(label, { type: ButtonType.Normal }).id(name)
        .width(width).height(40).padding({ left: 28, right: 6 }).borderRadius(8)
        .fontSize(14).fontWeight(FontWeight.Medium).fontColor(ink).backgroundColor(fill)
        .enabled(enabled()).onClick(action)
      SymbolGlyph(symbol).fontSize(17).fontColor([ink]).margin({ left: 13 })
        .opacity(enabled() ? 1 : 0.4).hitTestBehavior(HitTestMode.None)
    }.height(40)
  }

  @Builder
  backButton() {
    this.actionButton('return-library', '返回游戏库', $r('sys.symbol.arrow_left'), 118, WHITE, RAIL,
      () => !this.busy && !this.picking, () => this.goHome())
  }

  @Builder
  importButton() {
    if (this.operation === 'add') {
      Row({ space: 6 }) {
        LoadingProgress().color(JADE).width(17).height(17)
        Text('正在导入').id('library-importing').fontColor(DIM).fontSize(14)
      }.width(112).height(40).justifyContent(FlexAlign.Center)
    } else {
      this.actionButton('library-import', '导入游戏', $r('sys.symbol.plus'), 112, WHITE, '#303238',
        () => host.hasCore && !this.operation, () => { this.library('add'); })
    }
  }

  @Builder
  libraryHeader() {
    Row({ space: this.narrow ? 2 : 8 }) {
      if (this.narrow) {
        Image($r('app.media.eglantine')).width(28).height(28).draggable(false)
      } else {
        this.brand()
      }
      Blank()
      this.actionButton('library-diagnostics', '诊断', $r('sys.symbol.waveform'), 80, DIM, PANEL,
        () => !this.operation, () => {
          this.submitted = 0;
          this.clockResult = '';
          this.result = WAITING;
          this.page = Page.Diagnostic;
        })
      this.actionButton('library-settings', '设置', $r('sys.symbol.gearshape'), 80, WHITE, PANEL,
        () => !this.operation, () => { this.page = Page.Settings; })
      if (!this.narrow) {
        Divider().vertical(true).height(20).color(LINE).margin({ left: 6, right: 12 })
        this.importButton()
      }
    }.width('100%').height(this.shortWindow ? 54 : 68).padding({ left: 22, right: 22 }).backgroundColor(PANEL)
  }

  @Builder
  gameIcon(game: Game, size: number) {
    Stack() {
      if (game.id === DEMO.id) {
        Image($r('app.media.star_tide')).width('100%').height('100%').objectFit(ImageFit.Cover).draggable(false)
      } else if (game.icon) {
        Image(iconUri(game.icon)).width('100%').height('100%').objectFit(ImageFit.Contain).draggable(false)
          .alt($r('app.media.eglantine'))
      } else {
        SymbolGlyph($r('sys.symbol.gamecontroller')).fontSize(size * 0.53).fontColor([game.nx2 ? ROSE : JADE])
      }
    }.width(size).height(size).borderRadius(8).clip(true).backgroundColor(game.nx2 ? '#442732' : '#203B38')
  }

  @Builder
  gameRow(game: Game) {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 12 }) {
        this.gameIcon(game, 44)
        Column({ space: 4 }) {
          Text(game.title).fontColor(WHITE).fontSize(15).fontWeight(FontWeight.Medium)
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
          Text(game.id === DEMO.id ? '内置游戏' : `${game.format}  ·  ${sizeText(game.size)}`)
            .fontSize(12).fontColor(this.selected.id === game.id ? '#ABCEC3' : DIM).maxLines(1)
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
        if (this.compact || game.id === this.selected.id) {
          SymbolGlyph($r('sys.symbol.chevron_right')).fontSize(13)
            .fontColor([this.selected.id === game.id ? JADE : DIM])
        }
      }.width('100%')
    }.id(`library-item-${game.id}`).accessibilityText(game.title).width('100%').height(66)
    .padding({ left: 11, right: 13 }).borderRadius(8)
    .backgroundColor(this.selected.id === game.id ? '#203833' : PANEL)
    .onFocus(() => {
      if (!this.compact) {
        this.selected = game;
      }
    })
    .onKeyEvent((event: KeyEvent) => {
      if (event.keyCode !== KeyCode.KEYCODE_ENTER) {
        return false;
      }
      if (event.type === KeyType.Up) {
        this.play(game);
      }
      return true;
    })
    .onClick(() => {
      this.selected = game;
      this.expanded = this.compact;
    })
  }

  @Builder
  libraryList() {
    Column() {
      Row({ space: 8 }) {
        Text('游戏库').fontSize(19).fontWeight(FontWeight.Bold).fontColor(WHITE)
        Text(`${this.games.length}`).fontColor(DIM).fontSize(14)
        Blank()
        if (this.narrow && this.games.length > 0) {
          this.importButton()
        } else if (this.operation) {
          LoadingProgress().color(JADE).width(20).height(20)
        } else if (host.hasCore) {
          Button({ type: ButtonType.Normal }) {
            SymbolGlyph($r('sys.symbol.arrow_clockwise')).fontSize(17).fontColor([DIM])
          }.id('library-refresh').width(34).height(34).padding(0).backgroundColor(PANEL).borderRadius(6)
          .accessibilityText('刷新游戏库').bindTips('刷新游戏库').onClick(() => { this.library('list'); })
        }
      }.width('100%').height(46).padding({ left: 6, right: 3 })
      Search({ value: this.query, placeholder: '搜索游戏或格式' }).id('library-search')
        .searchIcon({ color: DIM, size: 16 }).height(38).borderRadius(8).backgroundColor('#27282E')
        .textFont({ size: 14 }).placeholderFont({ size: 14 }).fontColor(WHITE).placeholderColor(DIM)
        .caretStyle({ color: JADE, width: 2 }).margin({ top: 8, bottom: 16 })
        .onChange((value: string) => this.search(value))
        .onSubmit(() => { this.play(this.selected); })
        .keyboardShortcut('f', [ModifierKey.CTRL], () => this.focusControl('library-search'))
      if (this.matches().length > 0) {
        List({ space: 6 }) {
          ForEach(this.matches(), (game: Game) => {
            ListItem() {
              this.gameRow(game)
            }
          }, (game: Game) => `${game.id}:${game.title}:${game.size}:${game.icon}`)
        }.width('100%').layoutWeight(1).scrollBar(BarState.Auto)
      } else if (this.compact) {
        this.emptyLibrary()
      } else {
        Blank()
      }
      if (this.games.length && !this.shortWindow) {
        Divider().color(LINE)
        Row({ space: 8 }) {
          SymbolGlyph($r('sys.symbol.archivebox')).fontSize(15).fontColor([DIM])
          Text('NUP  ·  NRO  ·  ExeFS').fontSize(12).fontColor(DIM)
          if (this.games.some((game: Game) => game.id !== DEMO.id)) {
            Blank()
            Text(sizeText(this.games.reduce((sum: number, game: Game) => sum + game.size, 0)))
              .fontSize(12).fontColor(DIM).maxLines(1)
          }
        }.width('100%').height(46).padding({ left: 6 })
      }
    }.width(this.compact ? '100%' : 264).height('100%').padding({ left: 16, right: 16, top: 12 })
    .backgroundColor(PANEL)
  }

  @Builder
  emptyLibrary() {
    Column({ space: 12 }) {
      if (this.operation) {
        LoadingProgress().width(36).height(36).color(JADE)
        Text(this.operation === 'add' ? '正在导入游戏' : '正在更新游戏库').fontColor(DIM).fontSize(15)
      } else if (this.libraryError) {
        SymbolGlyph($r('sys.symbol.exclamationmark_triangle')).fontSize(36).fontColor([ROSE])
        Text(this.libraryError).fontColor(WHITE).fontSize(17).maxLines(3)
        if (host.hasCore) {
          Button('重试', { type: ButtonType.Normal }).backgroundColor(RAIL).fontColor(WHITE).borderRadius(8)
            .onClick(() => { this.library('list'); })
        }
      } else if (this.query.trim()) {
        SymbolGlyph($r('sys.symbol.magnifyingglass')).fontSize(36).fontColor([DIM])
        Text('没有匹配的游戏').fontColor(WHITE).fontWeight(FontWeight.Medium).fontSize(18)
        Button('清除搜索', { type: ButtonType.Normal }).backgroundColor(RAIL).fontColor(JADE).borderRadius(8)
          .onClick(() => this.search(''))
      } else {
        SymbolGlyph($r('sys.symbol.folder_badge_plus')).fontSize(44).fontColor([JADE])
        Text('游戏库为空').fontColor(WHITE).fontSize(21).fontWeight(FontWeight.Bold)
        Text('NUP  ·  NRO  ·  明文 ExeFS').fontColor(DIM).fontSize(14).margin({ bottom: 8 })
        this.actionButton('empty-import', '导入游戏', $r('sys.symbol.plus'), 118, DARK_JADE, JADE,
          () => !this.operation, () => { this.library('add'); })
      }
    }.layoutWeight(1).width('100%').height('100%').justifyContent(FlexAlign.Center).padding(12)
  }

  @Builder
  gameOptions() {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 9 }) {
        SymbolGlyph($r('sys.symbol.gamecontroller')).fontSize(18).fontColor([DIM])
        Text(this.docked ? '底座模式' : '掌机模式').fontSize(13).fontColor(DIM).margin({ right: 14 })
        SymbolGlyph($r('sys.symbol.rectangle_on_rectangle')).fontSize(16).fontColor([DIM])
        Text(this.linear ? '双线性' : '最近邻').fontSize(13).fontColor(DIM).margin({ right: 14 })
        SymbolGlyph(this.volume === 0 ? $r('sys.symbol.speaker_slash') : $r('sys.symbol.speaker_wave_2'))
          .fontSize(16).fontColor([DIM])
        Text(`${this.volume}%`).fontSize(13).fontColor(DIM)
        Blank()
        SymbolGlyph($r('sys.symbol.chevron_right')).fontSize(13).fontColor([DIM])
      }.width('100%')
    }.id('game-options').width('100%').height(30).borderRadius(6).backgroundColor(INK)
    .padding({ left: 1, right: 2 }).accessibilityText('游戏设置').enabled(!this.operation)
    .onClick(() => { this.page = Page.Settings; })
  }

  @Builder
  gameDetails() {
    Column() {
      if (this.compact) {
        Row() {
          this.actionButton('library-back', '游戏库', $r('sys.symbol.arrow_left'), 98, WHITE, INK,
            () => !this.operation, () => { this.expanded = false; })
        }.width('100%').padding({ left: 6 })
      }
      if (this.selected.id === DEMO.id) {
        Image($r('app.media.star_tide')).width('100%').layoutWeight(1).draggable(false)
          .objectFit(ImageFit.Cover).interpolation(ImageInterpolation.None).alt($r('app.media.eglantine'))
      } else {
        Column() {
          ForEach([this.selected], (game: Game) => {
            this.gameIcon(game, this.shortWindow ? 84 : 154)
          }, (game: Game) => `${game.id}:${this.shortWindow}`)
        }.width('100%').layoutWeight(1).justifyContent(FlexAlign.Center).backgroundColor('#202126')
        .clip(true)
      }
      Column({ space: this.shortWindow ? 8 : 18 }) {
        Row({ space: 12 }) {
          Column({ space: 5 }) {
            Text(this.selected.title).fontSize(28).fontWeight(FontWeight.Bold).fontColor(WHITE)
              .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            Text(this.selected.id === DEMO.id ? 'Star Tide  ·  内置游戏  ·  NRO' :
              `${this.selected.nx2 ? 'NX2' : 'NX'}  ·  ${this.selected.format}  ·  ${sizeText(this.selected.size)}`)
              .fontColor(DIM).fontSize(13).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
          }.layoutWeight(1).alignItems(HorizontalAlign.Start)
          if (this.selected.id !== DEMO.id) {
            Button({ type: ButtonType.Normal }) {
              SymbolGlyph($r('sys.symbol.trash')).fontSize(18).fontColor([ROSE])
            }.id('game-remove').borderRadius(8).padding(0).width(40).height(40).backgroundColor(RAIL)
            .enabled(!this.operation).bindTips('从游戏库移除').accessibilityText('从游戏库移除')
            .onClick(() => { this.remove(); })
          }
          if (this.selected.id === DEMO.id) {
            this.actionButton('game-demo', '开始游戏', $r('sys.symbol.play_fill'), 132, DARK_JADE, JADE,
              () => !this.operation, () => this.play(this.selected))
          } else {
            this.actionButton('game-play', '开始游戏', $r('sys.symbol.play_fill'), 124, DARK_JADE, JADE,
              () => !this.operation, () => this.play(this.selected))
          }
        }.width('100%')
        if (!this.shortWindow && !this.narrow) {
          Divider().color(LINE)
          this.gameOptions()
        }
      }.width('100%').padding({ left: this.narrow ? 14 : 26, right: this.narrow ? 14 : 26,
        top: this.shortWindow ? 12 : 22, bottom: this.shortWindow ? 12 : 24 })
    }.height('100%').layoutWeight(1)
  }

  @Builder
  libraryPage() {
    this.libraryHeader()
    Divider().color(LINE)
    Row() {
      if (!this.compact || !this.expanded) {
        this.libraryList()
      }
      if (!this.compact) {
        Divider().vertical(true).color(LINE)
      }
      if (!this.compact || this.expanded) {
        if (this.selected.id.length) {
          this.gameDetails()
        } else {
          this.emptyLibrary()
        }
      }
    }.width('100%').layoutWeight(1)
  }

  @Builder
  optionPair(name: string, label: string, first: string, second: string, active: () => boolean,
    change: (value: boolean) => void) {
    Row({ space: 8 }) {
      Text(label).fontSize(15).fontColor(WHITE).layoutWeight(1)
      Row({ space: 2 }) {
        Button(first, { type: ButtonType.Normal }).id(`${name}-0`)
          .padding(0).height(32).width(this.narrow ? 84 : 106).borderRadius(6)
          .backgroundColor(active() ? RAIL : '#2A483F').fontColor(active() ? DIM : JADE).fontSize(14)
          .onClick(() => { change(false); this.saveSettings(); })
        Button(second, { type: ButtonType.Normal }).id(`${name}-1`)
          .padding(0).height(32).width(this.narrow ? 84 : 106).borderRadius(6)
          .backgroundColor(active() ? '#2A483F' : RAIL).fontColor(active() ? JADE : DIM).fontSize(14)
          .onClick(() => { change(true); this.saveSettings(); })
      }.padding(3).borderRadius(8).backgroundColor(RAIL)
    }.width('100%').height(50)
  }

  @Builder
  cpuButton(index: number) {
    Button(CPU_MODES[index], { type: ButtonType.Normal }).id(`cpu-mode-${index}`)
      .padding(0).height(32).width(this.narrow ? 68 : 84).borderRadius(6)
      .backgroundColor(this.cpuMode === index ? '#2A483F' : RAIL)
      .fontColor(this.cpuMode === index ? JADE : DIM).fontSize(this.narrow ? 12 : 14)
      .enabled(index !== 2 || this.multicore)
      .onClick(() => {
        this.cpuMode = index;
        this.saveSettings();
      })
  }

  @Builder
  displayButton(name: string, values: string[], index: number, active: () => number, change: (index: number) => void) {
    Button(values[index], { type: ButtonType.Normal }).id(`${name}-${index}`)
      .padding(0).height(32).width(this.narrow ? 55 : 70).borderRadius(6)
      .backgroundColor(active() === index ? '#2A483F' : RAIL)
      .fontColor(active() === index ? JADE : DIM).fontSize(14)
      .onClick(() => {
        change(index);
        this.saveSettings();
      })
  }

  @Builder
  displayChoice(name: string, label: string, values: string[], active: () => number, change: (index: number) => void) {
    Row({ space: 8 }) {
      Text(label).fontSize(15).fontColor(WHITE).layoutWeight(1)
      Row({ space: 2 }) {
        this.displayButton(name, values, 0, active, change)
        this.displayButton(name, values, 1, active, change)
        this.displayButton(name, values, 2, active, change)
      }.padding(3).borderRadius(8).backgroundColor(RAIL)
    }.width('100%').height(50)
  }

  @Builder
  targetButton(index: number) {
    Button(SCALES[index], { type: ButtonType.Normal }).id(`resolution-${index}`)
      .padding(0).height(32).layoutWeight(index === 6 ? 1.4 : 1).borderRadius(6)
      .backgroundColor(this.resolution === index ? '#2A483F' : RAIL)
      .fontColor(this.resolution === index ? JADE : DIM).fontSize(14)
      .onClick(() => {
        this.resolution = index;
        this.saveSettings();
      })
  }

  @Builder
  targetButtons() {
    Row({ space: 2 }) {
      this.targetButton(3)
      this.targetButton(4)
      this.targetButton(5)
      this.targetButton(6)
    }.width(this.narrow ? '100%' : 308).padding(3).borderRadius(8).backgroundColor(RAIL)
  }

  @Builder
  renderTargets() {
    if (this.narrow) {
      Column({ space: 6 }) {
        Text('NS2 渲染预设 · 1080p 基准').fontSize(15).fontColor(WHITE)
        this.targetButtons()
      }.width('100%').alignItems(HorizontalAlign.Start).margin({ top: 8, bottom: 6 })
    } else {
      Row({ space: 8 }) {
        Column({ space: 2 }) {
          Text('NS2 渲染预设').fontSize(15).fontColor(WHITE)
          Text('1080p 基准').fontSize(12).fontColor(DIM)
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
        this.targetButtons()
      }.width('100%').height(52)
    }
  }

  @Builder
  performanceSwitch(name: string, label: string, active: () => boolean, change: (value: boolean) => void) {
    Row({ space: 12 }) {
      Text(label).fontSize(15).fontColor(WHITE).layoutWeight(1)
      Toggle({ type: ToggleType.Switch, isOn: active() }).id(name)
        .selectedColor(JADE).switchPointColor(active() ? DARK_JADE : WHITE).accessibilityText(label)
        .onChange((value: boolean) => {
          change(value);
          this.saveSettings();
        })
    }.width('100%').height(46)
  }

  @Builder
  bindingButton(group: string, index: number) {
    Column({ space: 4 }) {
      Text(CONTROL_NAMES[index]).fontSize(12).fontWeight(FontWeight.Medium)
        .fontColor(this.bindingIndex === index ? JADE : DIM)
      Button(this.bindingIndex === index ? '待输入' : keyName(this.bindings[index]), { type: ButtonType.Normal })
        .id(`key-bind-${index}`).width('100%').height(36).padding(0).borderRadius(6)
        .fontSize(14).fontWeight(FontWeight.Medium)
        .fontColor(this.bindingIndex === index ? DARK_JADE : this.bindings[index] === DEFAULT_KEYS[index] ? WHITE : JADE)
        .backgroundColor(this.bindingIndex === index ? JADE : RAIL)
        .accessibilityText(`${group} ${CONTROL_NAMES[index]} · ${keyName(this.bindings[index])}`)
        .bindTips(this.bindingIndex === index ? 'Esc 取消' : `默认键 · ${keyName(DEFAULT_KEYS[index])}`)
        .focusOnTouch(true)
        .onClick(() => { this.editBinding(index); })
        .onKeyPreIme((event: KeyEvent) => this.captureBinding(event))
        .onBlur(() => {
          if (this.bindingIndex === index) {
            this.cancelBinding();
          }
        })
    }.layoutWeight(1)
  }

  @Builder
  bindingGroup(label: string, start: number) {
    if (this.narrow) {
      Text(label).fontSize(14).fontColor(WHITE).margin({ top: 12, bottom: 4 })
    }
    Row({ space: this.narrow ? 6 : 10 }) {
      if (!this.narrow) {
        Text(label).fontSize(14).fontColor(WHITE).width(78).margin({ top: 18 })
      }
      this.bindingButton(label, start)
      this.bindingButton(label, start + 1)
      this.bindingButton(label, start + 2)
      this.bindingButton(label, start + 3)
      if (start === 20) {
        this.bindingButton(label, start + 4)
      }
    }.width('100%').height(this.narrow ? 60 : 72)
  }

  @Builder
  keyboardSettings() {
    Row({ space: 8 }) {
      SymbolGlyph($r('sys.symbol.keyboard')).fontSize(20).fontColor([JADE])
      Text('键盘映射').fontSize(18).fontWeight(FontWeight.Medium).fontColor(WHITE)
      Blank()
      if (this.bindingIndex >= 0) {
        Button('取消', { type: ButtonType.Normal }).id('key-cancel').width(54).height(34)
          .padding(0).borderRadius(6).fontSize(14).fontColor(JADE).backgroundColor('#203833')
          .onClick(() => { this.cancelBinding(); })
      }
      Button('恢复默认', { type: ButtonType.Normal }).id('key-reset').width(84).height(34)
        .padding(0).borderRadius(6).fontSize(14).fontColor(WHITE).backgroundColor(RAIL)
        .onClick(() => { this.resetBindings(); })
    }.width('100%').margin({ bottom: 8 })
    this.bindingGroup('左摇杆', 0)
    this.bindingGroup('右摇杆', 4)
    this.bindingGroup('方向键', 8)
    this.bindingGroup('动作键', 12)
    this.bindingGroup('肩键', 16)
    this.bindingGroup('其他', 20)
  }

  @Builder
  settingsPage() {
    Row({ space: 18 }) {
      this.backButton()
      if (!this.narrow) {
        this.brand()
      }
    }.width('100%').height(64).backgroundColor(PANEL).padding({ left: 18 })
    Divider().color(LINE)
    Scroll() {
      Column() {
        Text('设置').fontColor(WHITE).fontSize(25).fontWeight(FontWeight.Bold).margin({ bottom: 12 })
        this.optionPair('mode', '主机模式', '掌机', '底座', () => this.docked,
          (value: boolean) => { this.docked = value; })
        this.displayChoice('resolution', this.resolution < 3 ? '渲染倍率' : `NX 倍率 ${SCALES[this.lastScale]}`,
          SCALES, () => this.resolution, (index: number) => {
            this.resolution = index;
            this.lastScale = index;
          })
        this.renderTargets()
        this.displayChoice('frame-limit', '帧率上限', FRAME_LIMITS, () => this.frameLimit,
          (index: number) => { this.frameLimit = index; })
        this.optionPair('filter', '缩放滤镜', '最近邻', '双线性', () => this.linear,
          (value: boolean) => { this.linear = value; })
        Row({ space: 10 }) {
          Text('音量').fontColor(WHITE).fontSize(15).layoutWeight(1)
          SymbolGlyph(this.volume === 0 ? $r('sys.symbol.speaker_slash') : $r('sys.symbol.speaker_wave_2'))
            .fontSize(16).fontColor([DIM])
          Slider({ value: this.volume, min: 0, max: 100, step: 1 }).id('game-volume')
            .blockColor(WHITE).selectedColor(JADE).trackColor(LINE).width(this.narrow ? 105 : 150)
            .onChange((value: number, mode: SliderChangeMode) => {
              this.volume = Math.round(value);
              if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) {
                this.saveSettings();
              }
            })
          Text(`${this.volume}%`).width(46).textAlign(TextAlign.End).fontSize(14).fontColor(WHITE)
        }.width('100%').height(50)
        Divider().color(LINE).margin({ top: 8, bottom: 8 })
        this.performanceSwitch('cpu-multicore', '多核 CPU', () => this.multicore,
          (value: boolean) => {
            this.multicore = value;
            if (!value && this.cpuMode === 2) {
              this.cpuMode = 0;
            }
          })
        Row({ space: 8 }) {
          Text('执行模式').fontSize(15).fontColor(WHITE).layoutWeight(1)
          Row({ space: 2 }) {
            this.cpuButton(0)
            this.cpuButton(1)
            this.cpuButton(2)
          }.padding(3).borderRadius(8).backgroundColor(RAIL)
        }.width('100%').height(50)
        this.performanceSwitch('shader-cache', '着色器缓存', () => this.shaderCache,
          (value: boolean) => { this.shaderCache = value; })
        this.performanceSwitch('shader-async', '异步编译着色器', () => this.asyncShaders,
          (value: boolean) => { this.asyncShaders = value; })
        this.performanceSwitch('nx2-parallel', 'NX2 并行图形（实验性 · 低精度）', () => this.parallelGraphics,
          (value: boolean) => { this.parallelGraphics = value; })
        Divider().color(LINE).margin({ top: 16, bottom: 24 })
        this.keyboardSettings()
      }.width('100%').constraintSize({ maxWidth: 680 }).alignItems(HorizontalAlign.Start)
      .padding({ left: this.narrow ? 12 : 20, right: this.narrow ? 12 : 20, top: 18, bottom: 28 })
    }.width('100%').layoutWeight(1).align(Alignment.Top).scrollBar(BarState.Auto)
  }

  @Builder
  guestWindow() {
    XComponent({ type: XComponentType.SURFACE, controller: this.surface })
      .id('guest-window').width('100%').height('100%').backgroundColor(Color.Black)
      .focusable(true).defaultFocus(true).focusOnTouch(true)
      .onFocus(() => {
        this.surfaceFocused = true;
        this.syncKeyboard();
      })
      .onBlur(() => {
        this.surfaceFocused = false;
        this.releaseKeys();
      })
      .onKeyEvent((event: KeyEvent) => this.handleKey(event))
  }

  @Builder
  startupOverlay() {
    Column() {
      Column({ space: this.shortWindow ? 10 : 18 }) {
        if (this.selected.id === DEMO.id) {
          Image($r('app.media.star_tide')).width(this.shortWindow ? 128 : 224).aspectRatio(16 / 9)
            .objectFit(ImageFit.Cover).interpolation(ImageInterpolation.None).borderRadius(8).draggable(false)
        } else {
          this.gameIcon(this.selected, this.shortWindow ? 64 : 120)
        }
        Text(this.selected.title).fontColor(WHITE).fontSize(this.shortWindow ? 18 : 23)
          .fontWeight(FontWeight.Bold).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        Column({ space: 10 }) {
          Row({ space: 8 }) {
            LoadingProgress().color(JADE).width(18).height(18)
            Text(startupText(this.startupStage)).id('game-stage').fontColor(WHITE).fontSize(15)
            Text(`${Math.floor(this.startupSeconds / 60)}:${(this.startupSeconds % 60).toString().padStart(2, '0')}`)
              .id('game-elapsed').fontFamily('monospace').fontColor(DIM).fontSize(14)
          }
          if (this.startupStage === StartupStage.Cache && this.shaderTotal > 0) {
            Row({ space: 12 }) {
              Progress({ value: this.shaderDone, total: this.shaderTotal, type: ProgressType.Linear })
                .layoutWeight(1).color(JADE).backgroundColor(LINE)
              Text(`${this.shaderDone} / ${this.shaderTotal}`).id('game-shaders').fontSize(13).fontColor(DIM)
            }.width('100%').constraintSize({ maxWidth: 300 })
          }
        }.width('100%')
        this.actionButton('game-hide-startup', '隐藏进度', $r('sys.symbol.eye_slash'), 116, DIM, RAIL,
          () => !this.stopping, () => {
            this.startupHidden = true;
            this.focusControl('guest-window');
          })
      }.width('100%').constraintSize({ maxWidth: 464 })
    }.id('game-startup').width('100%').height('100%').padding({ left: 18, right: 18 })
    .justifyContent(FlexAlign.Center).backgroundColor(INK)
  }

  @Builder
  playerPage() {
    Row({ space: this.narrow ? 6 : 12 }) {
      if (!this.compact) {
        this.brand()
        Divider().vertical(true).height(25).color(LINE).margin({ left: 3, right: 3 })
      } else if (!this.narrow) {
        Image($r('app.media.eglantine')).width(29).height(29).draggable(false)
      }
      Column({ space: 2 }) {
        Text(this.selected.title).fontColor(WHITE).fontSize(16).fontWeight(FontWeight.Medium)
          .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        if (!this.compact) {
          Text(`${this.docked ? '底座' : '掌机'}  ·  Vulkan  ·  ${CPU_STATUS[this.execution]}  ·  ` +
            `${this.renderSetting() < 3 ? '倍率' : '预设'} ${SCALES[this.renderSetting()]}  ·  窗口 ${this.extent}`)
            .id('game-execution')
            .fontColor(DIM).fontSize(12).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        } else {
          Text(`${SCALES[this.renderSetting()]}  ·  ${CPU_STATUS[this.execution]}`).id('game-execution')
            .fontColor(DIM).fontSize(12).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
        }
      }.alignItems(HorizontalAlign.Start).layoutWeight(1)
      Column({ space: 2 }) {
        Text(`${this.startupStage === StartupStage.Ready || this.startupHidden ? this.fps : '–'} FPS`)
          .id('game-fps').fontSize(13).fontColor(JADE).fontFamily('monospace').maxLines(1)
        if (this.frameLimit !== 0) {
          Text(`上限 ${FRAME_LIMITS[this.frameLimit]}`).id('game-frame-limit')
            .fontSize(11).fontColor(DIM).maxLines(1)
        }
      }.width(78)
      if (this.gameState === 3) {
        this.actionButton('game-pause', '继续', $r('sys.symbol.play_fill'), 82, DARK_JADE, JADE,
          () => !this.stopping, () => this.togglePause())
      } else {
        this.actionButton('game-pause', '暂停', $r('sys.symbol.pause'), 82, WHITE, LINE,
          () => this.gameState === 2 && !this.stopping, () => this.togglePause())
      }
      this.actionButton('game-stop', '停止', $r('sys.symbol.stop_circle_fill'), 82,
        ROSE, '#39252C', () => !this.stopping, () => this.stopGame())
    }.width('100%').height(62).padding({ left: this.narrow ? 10 : 20, right: this.narrow ? 10 : 20 })
    .backgroundColor(PANEL)
    Stack() {
      this.guestWindow()
      if (this.stopping || this.gameState === 0 || this.gameState === 3) {
        Column({ space: 12 }) {
          if (this.gameState === 3 && !this.stopping) {
            SymbolGlyph($r('sys.symbol.pause')).fontSize(32).fontColor([WHITE])
            Text('已暂停').fontColor(WHITE).fontSize(18).fontWeight(FontWeight.Medium)
          } else {
            LoadingProgress().color(JADE).width(38).height(38)
            Text('正在退出').fontColor(WHITE).fontSize(16)
          }
        }.width('100%').height('100%').justifyContent(FlexAlign.Center).backgroundColor('#A6111214')
        .hitTestBehavior(HitTestMode.None)
      } else if (this.startupStage !== StartupStage.Ready && !this.startupHidden) {
        this.startupOverlay()
      }
    }.width('100%').layoutWeight(1).backgroundColor(Color.Black)
  }

  @Builder
  diagnosticPage() {
    Column() {
      Row({ space: 14 }) {
        this.backButton()
        if (!this.narrow) {
          this.brand()
        }
        Blank()
        if (host.hasCore) {
          Button(this.guestRunning ? '停止' : '打开自制程序', { type: ButtonType.Normal })
            .height(42).width(132).borderRadius(8).backgroundColor(this.guestRunning ? '#FA8298' : '#70D8BC')
            .fontColor('#130E12').fontSize(15).fontWeight(FontWeight.Bold)
            .enabled(this.guestRunning || (!this.picking && !this.busy && this.extent.length > 0))
            .onClick(() => {
              if (this.guestRunning) {
                this.keyboard.cancelClock();
              } else {
                this.openGuest();
              }
            })
        }
      }.width('100%').height(84).padding({ left: 24, right: 24 })

      Stack() {
        this.guestWindow()
        if (this.busy && !this.guestRunning) {
          LoadingProgress().color('#F87D95').width(36).height(36)
        } else if (!this.guestRunning && this.result < 0 && !this.clockResult) {
          Column({ space: 10 }) {
            Text(resultText(this.result)).fontSize(20).fontWeight(FontWeight.Medium).fontColor('#FAF7F9')
            Text(this.result === -101 ? 'libeglantine_presenter.so' : `错误码 ${this.result}`)
              .fontColor('#BDB7BE').fontSize(14).fontFamily('monospace')
          }.width('100%').height('100%').justifyContent(FlexAlign.Center).backgroundColor('#0D0C0F')
        }
      }.width('100%').layoutWeight(1)

      Row({ space: 12 }) {
        Column({ space: 4 }) {
          Text(this.guestRunning ? this.guestLabel : (this.clockRunning ? '正在启动 NX2' :
            (this.busy ? '正在提交测试帧' : (this.clockResult || resultText(this.result)))))
            .maxLines(2).textOverflow({ overflow: TextOverflow.Ellipsis })
            .fontColor(this.statusError ? '#FF92A7' : (this.busy || this.result === WAITING ? '#FAF7F9' :
              (this.result === 0 || this.clockResult.length > 0 ? '#70D8BC' : '#FF92A7')))
            .fontWeight(FontWeight.Medium).fontSize(16)
          Text(`${this.extent} · 测试帧 ${this.submitted} · 按键 ${this.heldKeys}`)
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).fontSize(13).fontColor('#BDB7BE')
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
        if (host.hasCore && !this.guestRunning) {
          Button('测试 NX2', { type: ButtonType.Normal })
            .height(42).width(112).padding({ left: 8, right: 8 }).borderRadius(8)
            .backgroundColor('#70D8BC').fontColor('#0D2821')
            .fontSize(15).fontWeight(FontWeight.Bold).enabled(!this.picking && !this.busy && this.extent.length > 0)
            .onClick(() => this.test(true))
        }
        if (!this.guestRunning) {
          Button('测试色条', { type: ButtonType.Normal })
            .height(42).width(112).padding({ left: 8, right: 8 }).borderRadius(8)
            .backgroundColor('#FA8298').fontColor('#200B12')
            .fontSize(15).fontWeight(FontWeight.Bold).enabled(!this.picking && !this.busy && this.extent.length > 0)
            .onClick(() => this.test())
        }
      }.width('100%').height(88).padding({ left: 24, right: 24 })
    }.width('100%').height('100%').backgroundColor($r('app.color.background'))
  }

  build() {
    Column() {
      if (this.page === Page.Player) {
        this.playerPage()
      } else if (this.page === Page.Diagnostic) {
        this.diagnosticPage()
      } else if (this.page === Page.Settings) {
        this.settingsPage()
      } else {
        this.libraryPage()
      }
    }.width('100%').height('100%').backgroundColor(INK)
    .onSizeChange((previous: SizeOptions, current: SizeOptions) => {
      this.compact = Number(current.width) < 720;
      this.narrow = Number(current.width) < 530;
      this.shortWindow = Number(current.height) < 430;
    })
  }
}
