// Shared by the browser bundles and the local Node entry points.
const supportedLocales = ["en", "ja", "ru", "tr", "vi", "zh-CN"] as const;
export type Locale = (typeof supportedLocales)[number];

export function resolveLocale(languages: readonly string[]): Locale {
  for (const language of languages) {
    // Accept both browser language tags and POSIX locales such as tr_TR.UTF-8.
    const primary = language.trim().toLowerCase().split(/[-_.@]/, 1)[0];
    if (primary === "c" || primary === "posix") return "en";
    const match = supportedLocales.find(tag => tag.split("-", 1)[0] === primary);
    if (match) return match;
  }
  return "en";
}
