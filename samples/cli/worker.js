import console from '../../modules/console/console.js'
import { double } from './lib.js';

onmessage = (event) => {
  console.log('worker received', event.data);
  postMessage({ answer: double(event.data.value) });
};
