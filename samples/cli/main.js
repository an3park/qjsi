import { double } from './lib.js';

console.log('local double', double(21));

const worker = new Worker('./worker.js');
worker.onmessage = (event) => {
  console.log('worker answered', event.data.answer);
  worker.terminate();
};
worker.onerror = (event) => {
  console.error('worker error', event.message);
  worker.terminate();
};
worker.postMessage({ value: 21 });
