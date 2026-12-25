import { useCallback, useEffect, useRef, useState } from 'react'
import { Code, Moon, Route, Sun } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { cn } from '@/lib/utils'
import { useEngine } from './engine/useEngine'
import { Toasts, useToasts } from './parts/Toasts'
import { Tour } from './parts/Tour'
import { rememberTour, tourSeen } from './seen'
import { HowItWorks } from './tabs/HowItWorks'
import { Replay } from './tabs/Replay'
import { freshSetup, Simulator, type Setup } from './tabs/Simulator'
import { useTheme } from './theme'

const tabs = [
  { id: 'simulator', name: 'Simulator' },
  { id: 'nasdaq', name: 'Nasdaq replay' },
  { id: 'how', name: 'How it works' },
] as const
type Tab = (typeof tabs)[number]['id']

const fromHash = (): Tab => tabs.find((t) => `#${t.id}` === location.hash)?.id ?? 'simulator'

export function App() {
  const engine = useEngine()
  const [tab, setTab] = useState<Tab>(fromHash)
  const [spot, setSpot] = useState('') // the panel to point at, plus a number so that asking twice works
  const [setup, setSetup] = useState<Setup>(freshSetup)
  const [theme, switchTheme] = useTheme()
  const toasts = useToasts()
  const [touring, setTouring] = useState(() => !tourSeen())
  const endTour = useCallback(() => { rememberTour(); setTouring(false) }, [])
  const asked = useRef(0)

  useEffect(() => {
    const onHash = () => setTab(fromHash())
    addEventListener('hashchange', onHash)
    return () => removeEventListener('hashchange', onHash)
  }, [])

  const { send } = engine
  useEffect(() => {
    const show = () =>
      send({
        kind: 'show',
        what: document.hidden ? 'none' : tab === 'simulator' ? 'sim' : tab === 'nasdaq' ? 'replay' : 'none',
      })
    show()
    document.addEventListener('visibilitychange', show)
    return () => document.removeEventListener('visibilitychange', show)
  }, [tab, send])

  const point = useCallback((panel: string) => {
    setSpot(`${panel}/${++asked.current}`)
    location.hash = 'simulator'
  }, [])
  useEffect(() => {
    if (!spot) return
    const t = setTimeout(() => setSpot(''), 6000)
    return () => clearTimeout(t)
  }, [spot])

  return (
    <>
      <header className="sticky top-0 z-40 border-b bg-background/90 backdrop-blur">
        <div className="mx-auto flex max-w-[1440px] flex-wrap items-center gap-x-6 gap-y-2 px-4 py-2.5">
          <h1 className="flex items-center gap-2 text-lg font-extrabold"><img src="/icon.svg" alt="" className="size-6" />LatencyEngine</h1>
          <nav id="pages" aria-label="Pages" className="flex rounded-lg bg-muted p-1 max-sm:order-last max-sm:w-full">
            {tabs.map((t) => (
              <a key={t.id} href={`#${t.id}`} aria-current={t.id === tab ? 'page' : undefined} onClick={() => setSpot('')}
                className={cn('rounded-md px-3 py-1.5 text-center text-sm font-semibold whitespace-nowrap text-muted-foreground transition-colors hover:text-foreground max-sm:flex-1 max-sm:px-1', t.id === tab && 'bg-background text-foreground shadow-sm')}>
                {t.name}
              </a>
            ))}
          </nav>
          <div className="ml-auto flex gap-1">
            <Button variant="ghost" size="sm" onClick={() => { setTouring(true); location.hash = 'simulator' }}><Route /><span className="max-sm:sr-only">Walkthrough</span></Button>
            <Button asChild variant="ghost" size="sm"><a href="https://github.com/MallankG/LatencyEngine"><Code /><span className="max-sm:sr-only">Code</span></a></Button>
            <Button variant="ghost" size="icon-sm" aria-label={theme === 'dark' ? 'Light colours' : 'Dark colours'} onClick={switchTheme}>{theme === 'dark' ? <Sun /> : <Moon />}</Button>
          </div>
        </div>
      </header>
      <main className="mx-auto max-w-[1440px] px-4 pt-4 pb-20">
        {engine.broken ? (
          <div className="grid justify-items-start gap-4 py-10" role="alert">
            <p>The engine stopped: {engine.broken}</p>
            <Button onClick={() => location.reload()}>Reload the page</Button>
          </div>
        ) : tab === 'simulator' ? (
          <Simulator engine={engine} spot={spot} onSpot={point} setup={setup} onSetup={setSetup} toast={toasts.push} />
        ) : tab === 'nasdaq' ? (
          <Replay engine={engine} />
        ) : (
          <HowItWorks engine={engine} onTry={point} />
        )}
      </main>
      {touring && tab === 'simulator' && engine.sim && !engine.broken && <Tour onEnd={endTour} />}
      <Toasts list={toasts.list} />
    </>
  )
}
