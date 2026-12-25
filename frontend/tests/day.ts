// A tiny day in Nasdaq's file format: three stocks with one buy and one sell
// order each, and one message after 9:45.
import { gzipSync } from 'node:zlib'

function message(type: string, locate: number, seconds: number, size: number, fill: (b: Buffer) => void) {
  const b = Buffer.alloc(2 + size)
  b.writeUInt16BE(size, 0)
  const m = b.subarray(2)
  m.write(type, 0)
  m.writeUInt16BE(locate, 1)
  m.writeUIntBE(seconds * 1e9, 5, 6)
  fill(m)
  return b
}

export function tinyDay(): Buffer {
  const names = ['AAPL', 'MSFT', 'ZZZ']
  const all = [message('S', 0, 9 * 3600, 12, (m) => m.write('O', 11))]
  names.forEach((name, i) => {
    all.push(message('R', i + 1, 9 * 3600, 39, (m) => m.write(name.padEnd(8), 11)))
    all.push(message('H', i + 1, 9 * 3600, 25, (m) => { m.write(name.padEnd(8), 11); m.write('T', 19) }))
  })
  names.forEach((name, i) => {
    for (const side of ['B', 'S'])
      all.push(message('A', i + 1, 9.5 * 3600 + i, 36, (m) => {
        m.writeBigUInt64BE(BigInt(10 * i + (side === 'B' ? 1 : 2)), 11)
        m.write(side, 19)
        m.writeUInt32BE(100, 20)
        m.write(name.padEnd(8), 24)
        m.writeUInt32BE(1_000_000 * (i + 1) + (side === 'B' ? 0 : 100), 32)
      }))
  })
  all.push(message('S', 0, 10 * 3600, 12, (m) => m.write('Q', 11)))
  return Buffer.concat(all)
}
export const packedDay = () => gzipSync(tinyDay())
