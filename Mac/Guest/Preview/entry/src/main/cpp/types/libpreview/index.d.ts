export const open: (id: string, files: string) => void;
export const close: () => void;
export const size: (width: number, height: number) => void;
export const touch: (x: number, y: number, down: number) => void;
export const connected: () => boolean;
export const request: (sockPath: string, payload: string) => string;
export const frameSize: () => string;
