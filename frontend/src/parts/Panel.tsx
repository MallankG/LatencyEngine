import { useEffect, useRef, type ReactNode } from 'react'

export function Panel(props: { id?: string; title: string; spot?: string; aside?: ReactNode; children: ReactNode }) {
  const box = useRef<HTMLElement>(null)
  const pointed = props.id !== undefined && props.spot === props.id
  useEffect(() => {
    if (!pointed) return
    box.current?.scrollIntoView({ block: 'center' })
    box.current?.focus({ preventScroll: true })
  }, [pointed])
  return (
    <section ref={box} id={props.id} tabIndex={pointed ? -1 : undefined} className={pointed ? 'panel pointed' : 'panel'} aria-label={props.title}>
      <div className="panel-head">
        <h2>{props.title}</h2>
        {props.aside}
      </div>
      {props.children}
    </section>
  )
}
