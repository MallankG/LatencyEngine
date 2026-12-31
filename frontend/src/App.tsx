import { useCallback, useEffect, useRef, useState } from 'react'
import { Code, Moon, Route, Sun } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { cn } from '@/lib/utils'
import { useEngine } from './engine/useEngine'
import { measure } from './parts/Panel'
import { Toasts, useToasts } from './parts/Toasts'
import { Tour } from './parts/Tour'
import { rememberTour, tourSeen } from './seen'
import { Cluster } from './tabs/Cluster'
import { HowItWorks } from './tabs/HowItWorks'
import { Replay } from './tabs/Replay'
import { freshSetup, Simulator, type Setup } from './tabs/Simulator'
import { useTheme } from './theme'

const tabs = [
  { id: 'simulator', name: 'Simulator' },
  { id: 'cluster', name: 'Cluster' },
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
        what: document.hidden ? 'none' : tab === 'simulator' ? 'sim' : tab === 'nasdaq' ? 'replay' : tab === 'cluster' ? 'cluster' : 'none',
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
      <header className="cover sticky top-0 z-40 border-b">
        <div className={cn(measure, 'flex flex-wrap items-center gap-x-7 max-sm:pt-1.5')}>
          <h1 className="broad flex items-center gap-2 text-[17px] font-bold tracking-tight">
            <svg viewBox="0 0 24 24" className="size-6" fill="none" strokeWidth="2.4" aria-hidden="true"><path d="M1 9h4V3h5v6h4V3h4v6h5" stroke="var(--cover-ink)" /><path d="M1 20h9v-5h5v5h8" stroke="var(--primary)" /></svg>
            LatencyEngine
          </h1>
          <nav id="pages" aria-label="Pages" className="flex h-11 gap-1 max-sm:order-last max-sm:w-full sm:h-12">
            {tabs.map((t) => (
              <a key={t.id} href={`#${t.id}`} aria-current={t.id === tab ? 'page' : undefined} onClick={() => { setSpot(''); scrollTo(0, 0) }}
                className={cn('relative flex items-center justify-center px-2.5 text-sm whitespace-nowrap text-muted-foreground transition-colors hover:text-foreground max-sm:flex-1 max-sm:px-1', t.id === tab && 'font-semibold text-foreground after:absolute after:inset-x-2.5 after:-bottom-px after:h-[3px] after:bg-foreground')}>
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
      <main className="pb-16">
        {engine.broken ? (
          <div className={cn(measure, 'grid justify-items-start gap-4 py-10')} role="alert">
            <p>The engine stopped: {engine.broken}</p>
            <Button onClick={() => location.reload()}>Reload the page</Button>
          </div>
        ) : tab === 'simulator' ? (
          <Simulator engine={engine} spot={spot} onSpot={point} setup={setup} onSetup={setSetup} toast={toasts.push} />
        ) : tab === 'cluster' ? (
          <Cluster engine={engine} />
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
