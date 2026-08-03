import { double } from './lib.js';

onmessage = (event) => {
  postMessage({ answer: double(event.data.value) });
  close();
};
