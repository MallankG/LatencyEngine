import { useState } from 'react'

type Theme = 'dark' | 'light'
const KEY = 'theme'

function saved(): Theme {
  try {
    return localStorage.getItem(KEY) === 'light' ? 'light' : 'dark'
  } catch {
    return 'dark' // storage is switched off
  }
}
function show(t: Theme) {
  document.documentElement.classList.toggle('dark', t === 'dark')
  document.querySelector('meta[name="theme-color"]')?.setAttribute('content', t === 'dark' ? '#0b0f1a' : '#edf0f7')
}
export const startTheme = () => show(saved())

export function useTheme(): [Theme, () => void] {
  const [theme, setTheme] = useState(saved)
  return [theme, () => {
    const next = theme === 'dark' ? 'light' : 'dark'
    show(next)
    setTheme(next)
    try { localStorage.setItem(KEY, next) } catch { /* only for this visit then */ }
  }]
}
