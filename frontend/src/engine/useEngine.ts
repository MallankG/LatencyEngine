import { useCallback, useEffect, useRef, useState } from 'react'
import type { ClusterCall, ClusterState, Golden, Opening, ReplayState, Reply, Request, SimCall, SimState } from './types'

export function useEngine() {
  const worker = useRef<Worker | null>(null)
  const [sim, setSim] = useState<SimState | null>(null)
  const [replay, setReplay] = useState<ReplayState | null>(null)
  const [cluster, setCluster] = useState<ClusterState | null>(null)
  const [golden, setGolden] = useState<Golden | null>(null)
  const [opening, setOpening] = useState<Opening | null>(null)
  const [fileError, setFileError] = useState('')
  const [broken, setBroken] = useState('')

  useEffect(() => {
    const w = new Worker(new URL('./worker.ts', import.meta.url), { type: 'module' })
    w.onmessage = (e: MessageEvent<Reply>) => {
      const r = e.data
      if (r.kind === 'sim') setSim(r.state)
      else if (r.kind === 'replay') setReplay(r.state)
      else if (r.kind === 'cluster') setCluster(r.state)
      else if (r.kind === 'golden') setGolden(r.result)
      else if (r.kind === 'opening') setOpening(r.progress)
      else if (r.kind === 'opened') setOpening(null)
      else if (r.kind === 'file-error') {
        setOpening(null)
        setFileError(r.text)
      }
      else setBroken(r.text)
    }
    w.onerror = (e) => setBroken(e.message || 'The engine could not be loaded.')
    worker.current = w
    return () => w.terminate()
  }, [])

  const send = useCallback((r: Request) => {
    if (r.kind === 'open') {
      setFileError('')
      setOpening({ share: 0, time: 0 })
    }
    worker.current?.postMessage(r)
  }, [])
  const act = useCallback((...call: SimCall) => send({ kind: 'sim', call }), [send])
  const steer = useCallback((...call: ClusterCall) => send({ kind: 'cluster', call }), [send])
  return { sim, replay, cluster, golden, opening, fileError, broken, send, act, steer }
}
export type Engine = ReturnType<typeof useEngine>
