import { useEffect, useRef, type ReactNode } from 'react'
import { Card, CardAction, CardContent, CardHeader, CardTitle } from '@/components/ui/card'
import { cn } from '@/lib/utils'

interface Props { id?: string; title: string; icon?: ReactNode; spot?: string; aside?: ReactNode; className?: string; children: ReactNode }

export function Panel({ id, title, icon, spot, aside, className, children }: Props) {
  const box = useRef<HTMLDivElement>(null)
  const pointed = id !== undefined && spot?.split('/')[0] === id
  useEffect(() => {
    if (!pointed) return
    box.current?.scrollIntoView({ block: 'center' })
    box.current?.focus({ preventScroll: true })
  }, [pointed, spot])
  return (
    <Card
      ref={box} id={id} role="region" aria-label={title} tabIndex={pointed ? -1 : undefined}
      className={cn('min-w-0 gap-3 py-4 transition-shadow', pointed && 'ring-3 ring-primary', className)}
    >
      <CardHeader className="items-center px-4">
        <CardTitle className="flex items-center gap-2 [&_svg]:size-4 [&_svg]:text-muted-foreground"><h2 className="flex items-center gap-2">{icon}{title}</h2></CardTitle>
        {aside && <CardAction className="-my-1.5">{aside}</CardAction>}
      </CardHeader>
      {/* Rows move all the time. Without this the browser scrolls the page to follow one of them. */}
      <CardContent className="min-w-0 px-4 [overflow-anchor:none]">{children}</CardContent>
    </Card>
  )
}
