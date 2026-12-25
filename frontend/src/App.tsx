import { useEffect, useState } from 'react'
import { useEngine } from './engine/useEngine'
import { HowItWorks } from './tabs/HowItWorks'
import { Replay } from './tabs/Replay'
import { Simulator } from './tabs/Simulator'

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
  const [spot, setSpot] = useState('') // the panel the tour points at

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

  const tryIt = (panel: string) => {
    setSpot(panel)
    location.hash = 'simulator'
  }

  return (
    <>
      <header className="top">
        <div className="title">
          <h1>LatencyEngine</h1>
          <p>A stock exchange written in C++, running inside this page.</p>
        </div>
        <nav aria-label="Pages">
          {tabs.map((t) => (
            <a key={t.id} href={`#${t.id}`} aria-current={t.id === tab ? 'page' : undefined} onClick={() => setSpot('')}>
              {t.name}
            </a>
          ))}
        </nav>
      </header>
      <main>
        {engine.broken ? (
          <div className="broken" role="alert">
            <p>The engine stopped: {engine.broken}</p>
            <button onClick={() => location.reload()}>Reload the page</button>
          </div>
        ) : tab === 'simulator' ? (
          <Simulator engine={engine} spot={spot} />
        ) : tab === 'nasdaq' ? (
          <Replay engine={engine} />
        ) : (
          <HowItWorks engine={engine} onTry={tryIt} />
        )}
      </main>
    </>
  )
}
