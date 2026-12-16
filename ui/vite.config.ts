import {defineConfig} from 'vite';
import {viteSingleFile} from 'vite-plugin-singlefile';
// Inline all assets for offline setup.
export default defineConfig({plugins: [viteSingleFile()]});
