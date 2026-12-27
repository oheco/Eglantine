export const present: (surfaceId: bigint, width: number, height: number) => Promise<number>;
export const hasCore: boolean;
export const hasDemo: boolean;

export interface WindowKeyboard {
  setFocused(focused: boolean): void;
  keyEvent(keyCode: number, down: boolean): number;
  readButton(keyCode: number): number;
  cancelClock(): void;
  pressedCount(): number;
  setPaused(paused: boolean): void;
  frameCount(): number;
  gameState(): number;
  executionMode(): number;
  startupStage(): number;
  shaderDone(): number;
  shaderTotal(): number;
  resize(width: number, height: number): void;
}

export const createKeyboard: () => WindowKeyboard;
export const runClock: (surfaceId: bigint, width: number, height: number, files: string,
  cache: string, keyboard: WindowKeyboard) => Promise<number>;
export const runHomebrew: (surfaceId: bigint, width: number, height: number, files: string,
  cache: string, keyboard: WindowKeyboard, programFd: number, metadataFd: number) => Promise<number>;
export const library: (files: string, action: string, id: string, names: string[],
  fds: number[]) => Promise<string>;
export const runGame: (surfaceId: bigint, width: number, height: number, files: string,
  cache: string, keyboard: WindowKeyboard, id: string, volume: number, docked: boolean,
  linear: boolean, options?: number) => Promise<number>;
