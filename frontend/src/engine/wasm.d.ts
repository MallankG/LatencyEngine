declare module '*/wasm/engine.js' {
  export interface EngineModule {
    HEAPU8: Uint8Array
    _malloc(bytes: number): number
    _free(at: number): void
    ccall(name: string, returns: 'number', types: [], args: []): number
    ccall(name: string, returns: 'string' | null, types: ('number' | 'string')[], args: (number | string)[]): string
  }
  export default function load(options?: { wasmBinary?: ArrayBuffer | Uint8Array }): Promise<EngineModule>
}
