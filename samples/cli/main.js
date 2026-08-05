import { double } from './lib.js';
import { sleep } from './sleep.js'

console.log('local double', double(21));

const worker = new Worker('./worker.js');
worker.onmessage = (event) => {
  print('worker answered', event.data.answer);
  worker.terminate();
};
worker.onerror = (event) => {
  print('worker error', event.message);
  worker.terminate();
};

await sleep(1000)

console.log('sending')

worker.postMessage({ value: 21 });

await sleep(1000)

console.log('final')
await sleep(1000)

console.log('final')
