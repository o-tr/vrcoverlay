import { defineConfig } from 'vite';

export default defineConfig({
  root: 'web',
  build: {
    outDir: '../dist',
    emptyOutDir: true,
    // The CSP has no data: sources, so keep every asset as a file.
    assetsInlineLimit: 0,
  },
  server: {
    host: '127.0.0.1',
    // Object form keeps the Host header, which the API compares with Origin.
    proxy: { '/api': { target: 'http://127.0.0.1:3000' } },
  },
});
