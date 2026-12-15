// The standalone Ark VM provides print.
declare function print(message: string): void;

function sieve(limit: number): number {
  const prime = new Uint8Array(limit);
  prime.fill(1);
  for (let p = 2; p * p < limit; p++) {
    if (prime[p] !== 0) {
      for (let j = p * p; j < limit; j += p) {
        prime[j] = 0;
      }
    }
  }
  let count = 0;
  for (let i = 2; i < limit; i++) {
    count += prime[i];
  }
  return count;
}

const start = Date.now();
const count = sieve(20000000);
const elapsed = Date.now() - start;
print(`${count} ${elapsed}`);
