import { describe as group, expect, it } from 'vitest'
import type { Note } from '../../src/engine/types'
import { clock, dayOfFile, describe, dollars, middle, parsePrice, parseShares, parseStocks, price, profit, shares } from '../../src/format'
import { ticks } from '../../src/parts/chartMath'

group('numbers', () => {
  it('writes them', () => {
    expect(price(999_900)).toBe('99.99')
    expect(dollars(-12_345_600)).toBe('−$1,234.56')
    expect(dollars(10_000, true)).toBe('+$1.00')
    expect(dollars(-20, true)).toBe('$0.00')
    expect(shares(-1200)).toBe('−1,200')
    expect(clock(34_265.9)).toBe('9:31:05')
    expect(clock(34_265.9, false)).toBe('9:31')
  })
  it('reads what people type', () => {
    expect(parsePrice('99.95')).toBe(999_500)
    expect(parsePrice(' 100 ')).toBe(1_000_000)
    expect(parsePrice('1.15')).toBe(11_500)
    for (const bad of ['', '0', '-1', '1.234', '1e3', 'abc', '999999']) expect(parsePrice(bad)).toBeNull()
    expect(parseShares('1000000')).toBe(1_000_000)
    for (const bad of ['', '0', '1.5', '1000001', '-3']) expect(parseShares(bad)).toBeNull()
  })
  it('reads tickers and the day of a file', () => {
    expect(parseStocks(' aapl, msft AAPL')).toBe('AAPL,MSFT')
    for (const bad of ['', 'A,B,C,D,E,F', 'AAPL;MSFT', '123']) expect(parseStocks(bad)).toBeNull()
    expect(dayOfFile('S121825-v50.txt.gz')).toBe('18 December 2025')
    expect(dayOfFile('12302019.NASDAQ_ITCH50.gz')).toBe('30 December 2019')
    for (const bad of ['small.itch', '99992019.gz', '1230201999.gz', '02302019.gz']) expect(dayOfFile(bad)).toBe('')
  })
  it('counts profit at the middle price', () => {
    expect(profit(-100 * 990_000, 100, 1_000_000)).toBe(1_000_000)
    expect(middle({ bids: [[100]], asks: [[200]], last: 1 })).toBe(150)
    expect(middle({ bids: [[200]], asks: [[100]], last: 7 })).toBe(7)
  })
  it('picks round prices for the axis', () => {
    expect(ticks(999_000, 1_001_000)).toEqual([999_000, 999_500, 1_000_000, 1_000_500, 1_001_000])
    for (const p of ticks(1_234, 987_654)) expect(p % 100).toBe(0)
  })
})

group('reports', () => {
  const base: Note = { no: 1, time: 0, type: 3, reason: 0, side: 0, price: 1_000_000, qty: 200, leaves: 0, auction: false }
  it('says what happened', () => {
    expect(describe(base)).toBe('Bought 200 at 100.00.')
    expect(describe({ ...base, side: 1, auction: true })).toBe('Sold 200 at 100.00 in the auction.')
    expect(describe({ ...base, type: 2, reason: 13 })).toContain('only limit orders')
    expect(describe({ ...base, type: 5, reason: 10 })).toBe('Cancelled 200.')
    expect(describe({ ...base, type: 5, reason: 11 })).toBe('The rest (200) was cancelled.')
    expect(describe({ ...base, type: 1 })).toBe('')
  })
})
