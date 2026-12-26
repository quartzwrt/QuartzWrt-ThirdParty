import { defineConfig } from 'vite';
import vue from '@vitejs/plugin-vue';

/*
 * Output: IIFE app.js + app.css committed under root/www/luci-static/resources/quartz-fancontrol/.
 * Entry contract: window.QuartzFancontrol.mount(el, host) (see root/www/luci-static/resources/view/fancontrol.js).
 * No external runtime; the Quartz theme supplies all --qz-* tokens.
 */
export default defineConfig({
  plugins: [vue()],

  define: {
    'process.env.NODE_ENV': JSON.stringify('production'),
    __VUE_OPTIONS_API__: false,
    __VUE_PROD_DEVTOOLS__: false,
    __VUE_PROD_HYDRATION_MISMATCH_DETAILS__: false
  },

  build: {
    outDir: '../root/www/luci-static/resources/quartz-fancontrol',
    emptyOutDir: true,
    target: 'es2019',
    cssCodeSplit: false,
    minify: 'esbuild',
    sourcemap: false,
    reportCompressedSize: true,
    lib: {
      entry: 'src/main.js',
      name: 'QuartzFancontrol',
      formats: ['iife'],
      fileName: () => 'app.js',
      cssFileName: 'app'
    },
    rollupOptions: {
      output: { inlineDynamicImports: true }
    }
  }
});
