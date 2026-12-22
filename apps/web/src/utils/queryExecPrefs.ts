const STORAGE_KEY = 'quesail_pref_continue_on_error_v1';
const EVENT_NAME = 'quesail:query-exec-prefs-changed';

export function getDefaultContinueOnError(): boolean {
  try {
    return localStorage.getItem(STORAGE_KEY) === '1';
  } catch {
    return false;
  }
}

export function setDefaultContinueOnError(enabled: boolean): void {
  try {
    localStorage.setItem(STORAGE_KEY, enabled ? '1' : '0');
  } catch {
    // ignore storage errors
  }
  if (typeof window !== 'undefined') {
    window.dispatchEvent(new CustomEvent(EVENT_NAME, { detail: { continueOnError: enabled } }));
  }
}

export function subscribeDefaultContinueOnError(cb: (enabled: boolean) => void): () => void {
  if (typeof window === 'undefined') return () => {};
  const handler = (ev: Event) => {
    const custom = ev as CustomEvent<{ continueOnError?: boolean }>;
    cb(Boolean(custom.detail?.continueOnError ?? getDefaultContinueOnError()));
  };
  window.addEventListener(EVENT_NAME, handler);
  return () => window.removeEventListener(EVENT_NAME, handler);
}
