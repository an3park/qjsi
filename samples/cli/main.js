import { double } from './lib.js';

print('local double', double(21));

const worker = new Worker('./worker.js');
worker.onmessage = (event) => {
  print('worker answered', event.data.answer);
  worker.terminate();
};
worker.onerror = (event) => {
  print('worker error', event.message);
  worker.terminate();
};
worker.postMessage({ value: 21 });
