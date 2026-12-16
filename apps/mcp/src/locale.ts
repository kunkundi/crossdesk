// Shared by the browser bundles and the local Node entry points.
export type Locale = "en" | "tr" | "zh-CN";

export function resolveLocale(languages: readonly string[]): Locale {
  for (const language of languages) {
    // Accept both browser language tags and POSIX locales such as tr_TR.UTF-8.
    const primary = language.trim().toLowerCase().split(/[-_.@]/, 1)[0];
    if (primary === "c" || primary === "posix") return "en";
    if (primary === "zh") return "zh-CN";
    if (primary === "tr" || primary === "en") return primary;
  }
  return "en";
}
