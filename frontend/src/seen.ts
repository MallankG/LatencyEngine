// Whether this visitor has already seen the walkthrough.
const KEY = 'tour'

export function tourSeen() {
  try {
    return localStorage.getItem(KEY) === 'seen'
  } catch {
    return false // storage is switched off
  }
}
export function rememberTour() {
  try { localStorage.setItem(KEY, 'seen') } catch { /* it shows again next time */ }
}
