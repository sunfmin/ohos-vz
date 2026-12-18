export const request: (socketPath: string, payloadJson: string) => string;
export const connected: (socketPath: string) => boolean;
export const previewOpen: (surfaceId: string, filesDir: string) => void;
export const previewClose: () => void;
export const previewSize: (width: number, height: number) => void;
export const previewTouch: (x: number, y: number, down: number) => void;
export const previewConnected: () => boolean;
export const previewFrameSize: () => string;
