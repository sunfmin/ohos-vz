export const request: (socketPath: string, payloadJson: string) => string;
export const connected: (socketPath: string) => boolean;
export const writePcmWav: (outPath: string, pcmData: ArrayBuffer, sampleRate: number, channels: number) => boolean;
export const unlinkFile: (path: string) => boolean;
