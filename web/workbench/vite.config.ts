import { defineConfig } from 'vite';
import vue from '@vitejs/plugin-vue';

// Built output goes to resources/web/workbench/ (static files a webview can load, relative paths).
export default defineConfig({
  plugins: [vue()],
  base: './',
  build: {
    outDir: '../../resources/web/workbench',
    emptyOutDir: true,
    assetsDir: 'assets',
    target: 'es2020',
  },
  server: { port: 5178 },
});
