import en, { I18nKey } from './en';
import zh from './zh';

declare const ty: any;

function detectLang(): 'zh' | 'en' {
  try {
    const info = typeof ty !== 'undefined' && ty.getSystemInfoSync ? ty.getSystemInfoSync() : null;
    const lang = String(info?.language || '').toLowerCase();
    if (lang.startsWith('zh')) return 'zh';
    if (lang.startsWith('en')) return 'en';
  } catch {
    /* ignore */
  }
  return 'zh';
}

const ACTIVE_LANG = detectLang();
const DICT = ACTIVE_LANG === 'zh' ? zh : en;

export function t(key: I18nKey, vars?: Record<string, string | number>): string {
  let text: string = DICT[key] || en[key] || key;
  if (vars) {
    Object.keys(vars).forEach((k) => {
      text = text.replace(`{${k}}`, String(vars[k]));
    });
  }
  return text;
}
