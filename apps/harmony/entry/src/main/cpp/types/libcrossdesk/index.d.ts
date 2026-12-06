export const mobileCommand: (json: string) => void;
export const mobileCursorPixels: () => ArrayBuffer | undefined;
export const mobilePoll: () => string;
export const mobileGenerateTrustKey: () => string;
export const mobileTrustInfo: (seed: string, deviceId: string) => string;
export const mobileNormalizeProxy: (input: string) => string | undefined;
export const mobileDirectEndpoint: (target: string, domainOnly?: boolean) => string;
export const mobileGameLayout: (request: string) => string;
