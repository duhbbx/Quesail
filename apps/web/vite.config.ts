import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';

export default defineConfig({
  plugins: [react()],
  server: {
    port: 5173,
    proxy: {
      '/api': {
        target: 'http://localhost:8080',
        changeOrigin: true,
        ws: true
      }
    }
  },
  build: {
    outDir: 'dist',
    sourcemap: false,
    chunkSizeWarningLimit: 1200,
    rollupOptions: {
      output: {
        manualChunks(id) {
          if (!id.includes('node_modules')) return undefined;
          if (id.includes('@ant-design/icons')) return 'antd-icons';
          if (id.includes('/antd/') || id.includes('@rc-component/')) return 'antd-core';
          if (id.includes('@xyflow/react')) return 'xyflow';
          if (id.includes('@xterm/')) return 'xterm';
          if (id.includes('@tanstack/')) return 'tanstack';
          if (id.includes('lucide-react')) return 'lucide';
          if (id.includes('@codemirror/lang-')) return 'codemirror-langs';
          if (id.includes('codemirror') || id.includes('@codemirror/')) return 'codemirror-core';
          if (id.includes('/react/') || id.includes('react-dom') || id.includes('react-router')) return 'react';
          return undefined;
        }
      }
    }
  }
});
