# Shotium 0.15.0 benchmark

[Interactive benchmark explorer](https://sj817.github.io/shotium/)

Result: **complete**; quality: **noisy**; evidence: **complete**. Profile **full**, seed `f2a1582f01773adbf540f29b68feecd0c66e3507`.

Conclusion: all platform outputs exist, but quality is noisy. Only rows marked pass and ranking-eligible are used; 4 platform(s) contain valid comparisons.

Every ratio is computed only when Shotium and the compared engine both pass and are ranking-eligible on the same platform, scenario and concurrency. No cross-platform ranking is produced.

## Six-platform overview

| platform | quality status | formal winner | formally ranked engines | comparable cells |
|:--|:--|:--|--:|--:|
| linux-x64 | pass | shotium | 4 | 10 |
| linux-arm64 | pass | shotium | 2 | 10 |
| win32-x64 | noisy | shotium | 1 | 10 |
| win32-arm64 | pass | no valid ranking | 0 | 0 |
| darwin-x64 | pass | shotium | 4 | 10 |
| darwin-arm64 | noisy | shotium | 3 | 8 |

## linux-x64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Relative elapsed time is normalized to Shotium = 1.000 in each eligible cell; **lower is better**. The score is the geometric mean within this platform only. A formal rank is awarded only to engines covering every comparable platform cell; partial coverage remains visible but is not ranked. Tied cell winners each receive one win.

Conclusion: shotium ranks first on this platform at 1.000× normalized elapsed time across 10 eligible cell(s), with 10 win(s).

| rank | engine | geometric mean relative time | eligible scenarios | eligible cells / platform cells | wins |
|--:|:--|--:|--:|--:|--:|
| 1 | shotium | 1.000× | 8 | 10 / 10 | 10 |
| 2 | puppeteer-shell | 12.878× | 8 | 10 / 10 | 0 |
| 3 | playwright-shell | 13.659× | 8 | 10 / 10 | 0 |
| 4 | puppeteer-chrome | 18.933× | 8 | 10 / 10 | 0 |
| not ranked (partial coverage) | playwright-chrome | 17.214× | 7 | 9 / 10 | 0 |

<details><summary>Coverage audit</summary>

- shotium: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- puppeteer-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- puppeteer-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`

</details>

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | pass | x64; /home/runner/work/shotium/shotium/apps/benchmark/node_modules/.pnpm/@pixel.js+shotium-linux-x64@0.15.0/node_modules/@pixel.js/shotium-linux-x64/shotium.node |
| puppeteer-shell | pass | x64; /home/runner/.cache/puppeteer/chrome-headless-shell/linux-152.0.7977.42/chrome-headless-shell-linux64/chrome-headless-shell |
| puppeteer-chrome | pass | x64; /home/runner/.cache/puppeteer/chrome/linux-152.0.7977.42/chrome-linux64/chrome |
| playwright-shell | pass | x64; /home/runner/.cache/ms-playwright/chromium_headless_shell-1234/chrome-headless-shell-linux64/chrome-headless-shell |
| playwright-chrome | fail | x64; /home/runner/.cache/ms-playwright/chromium-1234/chrome-linux64/chrome |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | playwright-chrome | pass | yes | 852 | 1122 | 1.123 | 15.49× |
| cold | 1 | puppeteer-chrome | pass | yes | 744 | 1229 | 1.145 | 13.53× |
| cold | 1 | puppeteer-shell | pass | yes | 531 | 593 | 1.927 | 9.65× |
| cold | 1 | playwright-shell | pass | yes | 668 | 733 | 1.480 | 12.15× |
| cold | 1 | shotium | pass | yes | 55 | 57 | 18.568 | 1.00× |
| cold-settled | 1 | puppeteer-chrome | pass | yes | 176.06 | 235.958 | 5.462 | 21.45× |
| cold-settled | 1 | playwright-chrome | pass | yes | 157.743 | 162.662 | 6.580 | 19.22× |
| cold-settled | 1 | playwright-shell | pass | yes | 127.425 | 131.173 | 7.866 | 15.52× |
| cold-settled | 1 | puppeteer-shell | pass | yes | 124.833 | 130.859 | 8.124 | 15.21× |
| cold-settled | 1 | shotium | pass | yes | 8.208 | 13.158 | 114.409 | 1.00× |
| lifecycle | 1 | puppeteer-chrome | pass | yes | 820.764 | 1127.844 | 1.159 | 16.27× |
| lifecycle | 1 | playwright-shell | pass | yes | 601.534 | 828.302 | 1.637 | 11.93× |
| lifecycle | 1 | puppeteer-shell | pass | yes | 530.401 | 1041.99 | 1.806 | 10.52× |
| lifecycle | 1 | shotium | pass | yes | 50.433 | 67.922 | 18.442 | 1.00× |
| lifecycle | 1 | playwright-chrome | fail | no | 2637.919 | 3695.884 | N/A | N/A |
| warm | 1 | shotium | pass | yes | 5.93 | 9.931 | 137.617 | 1.00× |
| warm | 1 | puppeteer-shell | pass | yes | 133.907 | 155.526 | 7.334 | 22.58× |
| warm | 1 | puppeteer-chrome | pass | yes | 203.292 | 217.081 | 4.892 | 34.28× |
| warm | 1 | playwright-shell | pass | yes | 140.2 | 154.83 | 7.011 | 23.64× |
| warm | 1 | playwright-chrome | pass | yes | 191.606 | 213.408 | 5.189 | 32.31× |
| batch | 1 | puppeteer-shell | pass | yes | 148.937 | 387.666 | 5.665 | 11.28× |
| batch | 1 | shotium | pass | yes | 13.208 | 257.329 | 30.277 | 1.00× |
| batch | 1 | playwright-shell | pass | yes | 156.026 | 390.364 | 5.461 | 11.81× |
| batch | 1 | playwright-chrome | pass | yes | 197.601 | 430.541 | 4.517 | 14.96× |
| batch | 1 | puppeteer-chrome | pass | yes | 235.563 | 481.386 | 3.769 | 17.83× |
| parallel | 1 | puppeteer-chrome | pass | yes | 193.993 | 437.755 | 4.721 | 23.93× |
| parallel | 1 | playwright-shell | pass | yes | 135.818 | 380.978 | 6.207 | 16.76× |
| parallel | 1 | shotium | pass | yes | 8.106 | 254.579 | 35.626 | 1.00× |
| parallel | 1 | puppeteer-shell | pass | yes | 134.511 | 370.483 | 6.129 | 16.59× |
| parallel | 1 | playwright-chrome | pass | yes | 163.437 | 388.817 | 5.327 | 20.16× |
| parallel | 2 | playwright-shell | pass | yes | 196.9 | 430.954 | 8.951 | 9.45× |
| parallel | 2 | shotium | pass | yes | 20.844 | 268.89 | 37.583 | 1.00× |
| parallel | 2 | puppeteer-shell | pass | yes | 197.906 | 466.319 | 8.706 | 9.49× |
| parallel | 2 | playwright-chrome | pass | yes | 244.575 | 513.856 | 7.513 | 11.73× |
| parallel | 2 | puppeteer-chrome | pass | yes | 343.369 | 552.17 | 5.561 | 16.47× |
| parallel | 4 | shotium | pass | yes | 41.507 | 291.689 | 38.274 | 1.00× |
| parallel | 4 | puppeteer-shell | pass | yes | 372.358 | 645.936 | 10.045 | 8.97× |
| parallel | 4 | playwright-chrome | pass | yes | 465.159 | 750.343 | 8.411 | 11.21× |
| parallel | 4 | puppeteer-chrome | pass | yes | 570.26 | 895.529 | 6.820 | 13.74× |
| parallel | 4 | playwright-shell | pass | yes | 375.658 | 776.601 | 9.832 | 9.05× |
| reuse-page | 1 | playwright-shell | pass | no | 72.59 | 105.7 | 12.904 | N/A |
| reuse-page | 1 | puppeteer-chrome | pass | no | 99.36 | 120.41 | 10.394 | N/A |
| reuse-page | 1 | playwright-chrome | pass | no | 110.182 | 450.299 | 5.718 | N/A |
| reuse-page | 1 | puppeteer-shell | pass | no | 83.429 | 104.737 | 11.419 | N/A |
| resident | 1 | shotium | pass | yes | 20 | 78 | 33.493 | 1.00× |
| resident | 1 | puppeteer-chrome | pass | yes | 635 | 671 | 1.616 | 31.75× |
| resident | 1 | playwright-shell | pass | yes | 695 | 732 | 1.513 | 34.75× |
| resident | 1 | puppeteer-shell | pass | yes | 594 | 632 | 1.783 | 29.70× |
| resident | 1 | playwright-chrome | pass | yes | 775 | 841 | 1.322 | 38.75× |
| faults | 1 | playwright-shell | pass | no | 14529.248 | 14529.248 | N/A | N/A |
| faults | 1 | puppeteer-chrome | pass | no | 9794.549 | 9794.549 | N/A | N/A |
| faults | 1 | shotium | pass | no | 5021.68 | 5021.68 | N/A | N/A |
| faults | 1 | playwright-chrome | pass | no | 14104.616 | 14104.616 | N/A | N/A |
| faults | 1 | puppeteer-shell | pass | no | 8272 | 8272 | N/A | N/A |
| soak | 4 | shotium | pass | yes | 39.707 | 304.462 | 39.590 | 1.00× |
| soak | 4 | playwright-shell | pass | yes | 287.025 | 594.615 | 12.337 | 7.23× |
| soak | 4 | puppeteer-shell | pass | yes | 301.889 | 659.056 | 12.228 | 7.60× |
| soak | 4 | playwright-chrome | pass | yes | 356.432 | 695.021 | 10.409 | 8.98× |
| soak | 4 | puppeteer-chrome | pass | yes | 473.28 | 866.022 | 8.202 | 11.92× |

## linux-arm64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Relative elapsed time is normalized to Shotium = 1.000 in each eligible cell; **lower is better**. The score is the geometric mean within this platform only. A formal rank is awarded only to engines covering every comparable platform cell; partial coverage remains visible but is not ranked. Tied cell winners each receive one win.

Conclusion: shotium ranks first on this platform at 1.000× normalized elapsed time across 10 eligible cell(s), with 10 win(s).

| rank | engine | geometric mean relative time | eligible scenarios | eligible cells / platform cells | wins |
|--:|:--|--:|--:|--:|--:|
| 1 | shotium | 1.000× | 8 | 10 / 10 | 10 |
| 2 | playwright-shell | 7.613× | 8 | 10 / 10 | 0 |
| not ranked (partial coverage) | playwright-chrome | 9.284× | 7 | 9 / 10 | 0 |

<details><summary>Coverage audit</summary>

- shotium: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`

</details>

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | pass | arm64; /home/runner/work/shotium/shotium/apps/benchmark/node_modules/.pnpm/@pixel.js+shotium-linux-arm64@0.15.0/node_modules/@pixel.js/shotium-linux-arm64/shotium.node |
| puppeteer-shell | n/a | startup: the package has no native browser for this platform architecture; throughput: the package has no native browser for this platform architecture; parallel: the package has no native browser for this platform architecture; resident: the package has no native browser for this platform architecture; resilience: the package has no native browser for this platform architecture |
| puppeteer-chrome | n/a | startup: the package has no native browser for this platform architecture; throughput: the package has no native browser for this platform architecture; parallel: the package has no native browser for this platform architecture; resident: the package has no native browser for this platform architecture; resilience: the package has no native browser for this platform architecture |
| playwright-shell | pass | arm64; /home/runner/.cache/ms-playwright/chromium_headless_shell-1234/chrome-linux/headless_shell |
| playwright-chrome | fail | arm64; /home/runner/.cache/ms-playwright/chromium-1234/chrome-linux/chrome |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | shotium | pass | yes | 55 | 58 | 18.182 | 1.00× |
| cold | 1 | playwright-chrome | pass | yes | 823 | 854 | 1.213 | 14.96× |
| cold | 1 | playwright-shell | pass | yes | 645 | 654 | 1.555 | 11.73× |
| cold-settled | 1 | playwright-shell | pass | yes | 130.193 | 147.508 | 7.451 | 7.25× |
| cold-settled | 1 | playwright-chrome | pass | yes | 173.228 | 191.115 | 5.924 | 9.65× |
| cold-settled | 1 | shotium | pass | yes | 17.946 | 18.349 | 55.177 | 1.00× |
| lifecycle | 1 | playwright-chrome | fail | no | 1626.353 | 1783.924 | N/A | N/A |
| lifecycle | 1 | playwright-shell | pass | yes | 575.266 | 648.211 | 1.702 | 10.04× |
| lifecycle | 1 | shotium | pass | yes | 57.31 | 68.738 | 17.067 | 1.00× |
| warm | 1 | shotium | pass | yes | 16.47 | 20.132 | 57.473 | 1.00× |
| warm | 1 | playwright-chrome | pass | yes | 167.335 | 198.519 | 5.746 | 10.16× |
| warm | 1 | playwright-shell | pass | yes | 137.022 | 150.235 | 7.138 | 8.32× |
| batch | 1 | playwright-chrome | pass | yes | 189.11 | 405.999 | 4.732 | 7.93× |
| batch | 1 | playwright-shell | pass | yes | 157.866 | 389.474 | 5.575 | 6.62× |
| batch | 1 | shotium | pass | yes | 23.854 | 258.345 | 23.772 | 1.00× |
| parallel | 1 | shotium | pass | yes | 25.202 | 259.064 | 23.118 | 1.00× |
| parallel | 1 | playwright-shell | pass | yes | 159.631 | 927.528 | 4.876 | 6.33× |
| parallel | 1 | playwright-chrome | pass | yes | 204.344 | 435.277 | 4.437 | 8.11× |
| parallel | 2 | playwright-shell | pass | yes | 225.261 | 475.265 | 8.000 | 4.96× |
| parallel | 2 | playwright-chrome | pass | yes | 289.326 | 556.719 | 6.429 | 6.37× |
| parallel | 2 | shotium | pass | yes | 45.425 | 311.844 | 25.426 | 1.00× |
| parallel | 4 | playwright-chrome | pass | yes | 480.778 | 745.196 | 7.821 | 5.91× |
| parallel | 4 | shotium | pass | yes | 81.38 | 341.921 | 26.682 | 1.00× |
| parallel | 4 | playwright-shell | pass | yes | 390.643 | 654.636 | 9.386 | 4.80× |
| reuse-page | 1 | playwright-chrome | pass | no | 66.632 | 83.141 | 14.815 | N/A |
| reuse-page | 1 | playwright-shell | pass | no | 66.741 | 89.731 | 14.629 | N/A |
| resident | 1 | playwright-chrome | pass | yes | 573 | 639 | 1.824 | 26.05× |
| resident | 1 | playwright-shell | pass | yes | 483 | 581 | 1.979 | 21.95× |
| resident | 1 | shotium | pass | yes | 22 | 31 | 42.945 | 1.00× |
| faults | 1 | shotium | pass | no | 4619.928 | 4619.928 | N/A | N/A |
| faults | 1 | playwright-shell | pass | no | 15589.56 | 15589.56 | N/A | N/A |
| faults | 1 | playwright-chrome | pass | no | 15583.522 | 15583.522 | N/A | N/A |
| soak | 4 | playwright-shell | pass | yes | 335.988 | 699.354 | 10.866 | 4.20× |
| soak | 4 | shotium | pass | yes | 79.941 | 354.607 | 27.584 | 1.00× |
| soak | 4 | playwright-chrome | pass | yes | 443.253 | 1273.918 | 8.729 | 5.54× |

## win32-x64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Relative elapsed time is normalized to Shotium = 1.000 in each eligible cell; **lower is better**. The score is the geometric mean within this platform only. A formal rank is awarded only to engines covering every comparable platform cell; partial coverage remains visible but is not ranked. Tied cell winners each receive one win.

Conclusion: shotium ranks first on this platform at 1.000× normalized elapsed time across 10 eligible cell(s), with 10 win(s).

| rank | engine | geometric mean relative time | eligible scenarios | eligible cells / platform cells | wins |
|--:|:--|--:|--:|--:|--:|
| 1 | shotium | 1.000× | 8 | 10 / 10 | 10 |
| not ranked (partial coverage) | playwright-shell | 10.990× | 7 | 9 / 10 | 0 |
| not ranked (partial coverage) | puppeteer-chrome | 19.816× | 8 | 9 / 10 | 0 |
| not ranked (partial coverage) | puppeteer-shell | 11.503× | 6 | 8 / 10 | 0 |
| not ranked (partial coverage) | playwright-chrome | 14.814× | 6 | 6 / 10 | 0 |

<details><summary>Coverage audit</summary>

- shotium: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`
- puppeteer-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- puppeteer-shell: `cold/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-chrome: `batch/c1`, `cold/c1`, `parallel/c1`, `resident/c1`, `soak/c4`, `warm/c1`

</details>

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | pass | x64; D:\a\shotium\shotium\apps\benchmark\node_modules\.pnpm\@pixel.js+shotium-win32-x64@0.15.0\node_modules\@pixel.js\shotium-win32-x64\shotium.node |
| puppeteer-shell | noisy | x64; C:\Users\runneradmin\.cache\puppeteer\chrome-headless-shell\win64-152.0.7977.42\chrome-headless-shell-win64\chrome-headless-shell.exe |
| puppeteer-chrome | noisy | x64; C:\Users\runneradmin\.cache\puppeteer\chrome\win64-152.0.7977.42\chrome-win64\chrome.exe |
| playwright-shell | noisy | x64; C:\Users\runneradmin\AppData\Local\ms-playwright\chromium_headless_shell-1234\chrome-headless-shell-win64\chrome-headless-shell.exe |
| playwright-chrome | fail | x64; C:\Users\runneradmin\AppData\Local\ms-playwright\chromium-1234\chrome-win64\chrome.exe |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | playwright-chrome | pass | yes | 755 | 1189 | 1.223 | 22.88× |
| cold | 1 | puppeteer-chrome | pass | yes | 768 | 832 | 1.283 | 23.27× |
| cold | 1 | puppeteer-shell | pass | yes | 652 | 656 | 1.549 | 19.76× |
| cold | 1 | playwright-shell | pass | yes | 569 | 578 | 1.765 | 17.24× |
| cold | 1 | shotium | pass | yes | 33 | 35 | 30.172 | 1.00× |
| cold-settled | 1 | puppeteer-chrome | pass | yes | 162.303 | 172.91 | 6.248 | 26.02× |
| cold-settled | 1 | playwright-chrome | noisy | no | 130.72 | 141.86 | 0.568 | N/A |
| cold-settled | 1 | playwright-shell | pass | yes | 143.138 | 149.05 | 7.204 | 22.95× |
| cold-settled | 1 | puppeteer-shell | noisy | no | 139.596 | 142.932 | 0.588 | N/A |
| cold-settled | 1 | shotium | pass | yes | 6.238 | 6.434 | 155.725 | 1.00× |
| lifecycle | 1 | puppeteer-chrome | pass | yes | 2066.134 | 2824.441 | 0.457 | 42.39× |
| lifecycle | 1 | playwright-shell | pass | yes | 596.493 | 734.874 | 1.632 | 12.24× |
| lifecycle | 1 | puppeteer-shell | pass | yes | 826.962 | 1316.56 | 1.134 | 16.97× |
| lifecycle | 1 | shotium | pass | yes | 48.742 | 111.119 | 16.935 | 1.00× |
| lifecycle | 1 | playwright-chrome | fail | no | 4859.128 | 5981.907 | N/A | N/A |
| warm | 1 | shotium | pass | yes | 4.54 | 8.396 | 179.821 | 1.00× |
| warm | 1 | puppeteer-shell | pass | yes | 149.322 | 168.601 | 6.772 | 32.89× |
| warm | 1 | puppeteer-chrome | pass | yes | 186.109 | 251.733 | 5.222 | 40.99× |
| warm | 1 | playwright-shell | noisy | no | 161.628 | 197.205 | 1.171 | N/A |
| warm | 1 | playwright-chrome | pass | yes | 149.841 | 192.038 | 6.570 | 33.00× |
| batch | 1 | puppeteer-shell | noisy | no | 10101.43 | 10101.43 | N/A | N/A |
| batch | 1 | shotium | pass | yes | 10.524 | 263.267 | 29.854 | 1.00× |
| batch | 1 | playwright-shell | pass | yes | 192.687 | 424.569 | 4.642 | 18.31× |
| batch | 1 | playwright-chrome | pass | yes | 186.321 | 408.3 | 4.765 | 17.70× |
| batch | 1 | puppeteer-chrome | pass | yes | 231.396 | 460.074 | 3.922 | 21.99× |
| parallel | 1 | puppeteer-chrome | pass | yes | 264.43 | 485.675 | 3.561 | 21.19× |
| parallel | 1 | playwright-shell | pass | yes | 197.23 | 420.136 | 4.502 | 15.81× |
| parallel | 1 | shotium | pass | yes | 12.477 | 266.564 | 30.230 | 1.00× |
| parallel | 1 | puppeteer-shell | pass | yes | 184.02 | 467.526 | 4.725 | 14.75× |
| parallel | 1 | playwright-chrome | pass | yes | 198.454 | 449.089 | 4.495 | 15.91× |
| parallel | 2 | playwright-shell | pass | yes | 261.434 | 510.814 | 6.980 | 7.81× |
| parallel | 2 | shotium | pass | yes | 33.476 | 308.517 | 31.379 | 1.00× |
| parallel | 2 | puppeteer-shell | pass | yes | 279.318 | 496.563 | 6.626 | 8.34× |
| parallel | 2 | playwright-chrome | noisy | no | 15438.133 | 15438.133 | N/A | N/A |
| parallel | 2 | puppeteer-chrome | noisy | no | N/A | N/A | N/A | N/A |
| parallel | 4 | shotium | pass | yes | 62.892 | 334.395 | 32.526 | 1.00× |
| parallel | 4 | puppeteer-shell | pass | yes | 431.719 | 819.805 | 8.670 | 6.86× |
| parallel | 4 | playwright-chrome | fail | no | 603.581 | 1190.073 | 2.498 | N/A |
| parallel | 4 | puppeteer-chrome | pass | yes | 800.805 | 1194.637 | 4.922 | 12.73× |
| parallel | 4 | playwright-shell | pass | yes | 440.179 | 741.439 | 8.232 | 7.00× |
| reuse-page | 1 | playwright-shell | pass | no | 103.654 | 120.645 | 9.504 | N/A |
| reuse-page | 1 | puppeteer-chrome | noisy | no | 10023.168 | 10023.168 | N/A | N/A |
| reuse-page | 1 | playwright-chrome | noisy | no | 11532.616 | 11532.616 | N/A | N/A |
| reuse-page | 1 | puppeteer-shell | pass | no | 102.278 | 123.597 | 9.529 | N/A |
| resident | 1 | shotium | pass | yes | 164 | 481 | 5.189 | 1.00× |
| resident | 1 | puppeteer-chrome | pass | yes | 734 | 1204 | 1.227 | 4.48× |
| resident | 1 | playwright-shell | pass | yes | 665 | 1172 | 1.309 | 4.05× |
| resident | 1 | puppeteer-shell | pass | yes | 658 | 802 | 1.476 | 4.01× |
| resident | 1 | playwright-chrome | pass | yes | 838 | 1010 | 1.191 | 5.11× |
| faults | 1 | playwright-shell | pass | no | 18465.808 | 18465.808 | N/A | N/A |
| faults | 1 | puppeteer-chrome | pass | no | 20965.375 | 20965.375 | N/A | N/A |
| faults | 1 | shotium | pass | no | 7416.355 | 7416.355 | N/A | N/A |
| faults | 1 | playwright-chrome | pass | no | 21272.945 | 21272.945 | N/A | N/A |
| faults | 1 | puppeteer-shell | pass | no | 15375.876 | 15375.876 | N/A | N/A |
| soak | 4 | shotium | pass | yes | 37.725 | 350.833 | 39.047 | 1.00× |
| soak | 4 | playwright-shell | pass | yes | 283.968 | 624.118 | 12.995 | 7.53× |
| soak | 4 | puppeteer-shell | pass | yes | 309.583 | 816.768 | 11.918 | 8.21× |
| soak | 4 | playwright-chrome | pass | yes | 367.011 | 825.262 | 10.145 | 9.73× |
| soak | 4 | puppeteer-chrome | pass | yes | 636.05 | 1161.448 | 6.111 | 16.86× |

## win32-arm64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Conclusion: no scenario/concurrency pair has both an eligible Shotium result and an eligible competitor result, so no ranking is produced.

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | pass | arm64; D:\a\shotium\shotium\apps\benchmark\node_modules\.pnpm\@pixel.js+shotium-win32-arm64@0.15.0\node_modules\@pixel.js\shotium-win32-arm64\shotium.node |
| puppeteer-shell | n/a | startup: the package has no native browser for this platform architecture; throughput: the package has no native browser for this platform architecture; parallel: the package has no native browser for this platform architecture; resident: the package has no native browser for this platform architecture; resilience: the package has no native browser for this platform architecture |
| puppeteer-chrome | n/a | startup: the package has no native browser for this platform architecture; throughput: the package has no native browser for this platform architecture; parallel: the package has no native browser for this platform architecture; resident: the package has no native browser for this platform architecture; resilience: the package has no native browser for this platform architecture |
| playwright-shell | n/a | startup: the package currently supplies an x64 browser on Windows arm64; throughput: the package currently supplies an x64 browser on Windows arm64; parallel: the package currently supplies an x64 browser on Windows arm64; resident: the package currently supplies an x64 browser on Windows arm64; resilience: the package currently supplies an x64 browser on Windows arm64 |
| playwright-chrome | n/a | startup: the package currently supplies an x64 browser on Windows arm64; throughput: the package currently supplies an x64 browser on Windows arm64; parallel: the package currently supplies an x64 browser on Windows arm64; resident: the package currently supplies an x64 browser on Windows arm64; resilience: the package currently supplies an x64 browser on Windows arm64 |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | shotium | pass | no | 45 | 48 | 22.013 | N/A |
| cold-settled | 1 | shotium | pass | no | 6.836 | 6.887 | 142.749 | N/A |
| lifecycle | 1 | shotium | pass | no | 64.548 | 118.151 | 14.087 | N/A |
| warm | 1 | shotium | pass | no | 5.075 | 8.748 | 169.650 | N/A |
| batch | 1 | shotium | pass | no | 13.363 | 280.131 | 26.655 | N/A |
| parallel | 1 | shotium | pass | no | 7.831 | 266.312 | 31.755 | N/A |
| parallel | 2 | shotium | pass | no | 18.385 | 270.582 | 36.521 | N/A |
| parallel | 4 | shotium | pass | no | 43.156 | 295.739 | 37.633 | N/A |
| resident | 1 | shotium | pass | no | 73 | 185 | 11.364 | N/A |
| faults | 1 | shotium | pass | no | 11041.891 | 11041.891 | N/A | N/A |
| soak | 4 | shotium | pass | no | 66.444 | 355.557 | 34.467 | N/A |

## darwin-x64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Relative elapsed time is normalized to Shotium = 1.000 in each eligible cell; **lower is better**. The score is the geometric mean within this platform only. A formal rank is awarded only to engines covering every comparable platform cell; partial coverage remains visible but is not ranked. Tied cell winners each receive one win.

Conclusion: shotium ranks first on this platform at 1.000× normalized elapsed time across 10 eligible cell(s), with 10 win(s).

| rank | engine | geometric mean relative time | eligible scenarios | eligible cells / platform cells | wins |
|--:|:--|--:|--:|--:|--:|
| 1 | shotium | 1.000× | 8 | 10 / 10 | 10 |
| 2 | playwright-shell | 12.839× | 8 | 10 / 10 | 0 |
| 3 | puppeteer-shell | 13.575× | 8 | 10 / 10 | 0 |
| 4 | puppeteer-chrome | 21.338× | 8 | 10 / 10 | 0 |
| not ranked (partial coverage) | playwright-chrome | 35.349× | 7 | 9 / 10 | 0 |

<details><summary>Coverage audit</summary>

- shotium: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- puppeteer-shell: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- puppeteer-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`
- playwright-chrome: `batch/c1`, `cold/c1`, `cold-settled/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `soak/c4`, `warm/c1`

</details>

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | pass | x64; /Users/runner/work/shotium/shotium/apps/benchmark/node_modules/.pnpm/@pixel.js+shotium-darwin-x64@0.15.0/node_modules/@pixel.js/shotium-darwin-x64/shotium.node |
| puppeteer-shell | pass | x64; /Users/runner/.cache/puppeteer/chrome-headless-shell/mac-152.0.7977.42/chrome-headless-shell-mac-x64/chrome-headless-shell |
| puppeteer-chrome | pass | x64; /Users/runner/.cache/puppeteer/chrome/mac-152.0.7977.42/chrome-mac-x64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing |
| playwright-shell | pass | x64; /Users/runner/Library/Caches/ms-playwright/chromium_headless_shell-1234/chrome-headless-shell-mac-x64/chrome-headless-shell |
| playwright-chrome | fail | x64; /Users/runner/Library/Caches/ms-playwright/chromium-1234/chrome-mac-x64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | playwright-chrome | pass | yes | 4110 | 6894 | 0.235 | 42.37× |
| cold | 1 | puppeteer-chrome | pass | yes | 3248 | 4509 | 0.307 | 33.48× |
| cold | 1 | puppeteer-shell | pass | yes | 1635 | 2537 | 0.569 | 16.86× |
| cold | 1 | playwright-shell | pass | yes | 1721 | 3001 | 0.554 | 17.74× |
| cold | 1 | shotium | pass | yes | 97 | 312 | 7.447 | 1.00× |
| cold-settled | 1 | puppeteer-chrome | pass | yes | 451.152 | 471.866 | 2.443 | 41.01× |
| cold-settled | 1 | playwright-chrome | pass | yes | 762.408 | 896.779 | 1.267 | 69.30× |
| cold-settled | 1 | playwright-shell | pass | yes | 269.466 | 338.077 | 3.634 | 24.49× |
| cold-settled | 1 | puppeteer-shell | pass | yes | 307.703 | 362.119 | 3.164 | 27.97× |
| cold-settled | 1 | shotium | pass | yes | 11.002 | 21.557 | 79.489 | 1.00× |
| lifecycle | 1 | puppeteer-chrome | pass | yes | 3035.739 | 3988.434 | 0.323 | 33.51× |
| lifecycle | 1 | playwright-shell | pass | yes | 1335.182 | 1967.734 | 0.727 | 14.74× |
| lifecycle | 1 | puppeteer-shell | pass | yes | 1638.6 | 2206.046 | 0.609 | 18.09× |
| lifecycle | 1 | shotium | pass | yes | 90.594 | 146.096 | 10.756 | 1.00× |
| lifecycle | 1 | playwright-chrome | fail | no | 5490.505 | 7146.752 | N/A | N/A |
| warm | 1 | shotium | pass | yes | 7.928 | 13.331 | 109.572 | 1.00× |
| warm | 1 | puppeteer-shell | pass | yes | 328.048 | 543.716 | 3.080 | 41.38× |
| warm | 1 | puppeteer-chrome | pass | yes | 470.654 | 550.033 | 2.059 | 59.37× |
| warm | 1 | playwright-shell | pass | yes | 341.531 | 474.769 | 3.021 | 43.08× |
| warm | 1 | playwright-chrome | pass | yes | 870.194 | 1020.664 | 1.152 | 109.76× |
| batch | 1 | puppeteer-shell | pass | yes | 356.839 | 766.491 | 2.659 | 21.67× |
| batch | 1 | shotium | pass | yes | 16.466 | 297.244 | 25.875 | 1.00× |
| batch | 1 | playwright-shell | pass | yes | 334.918 | 731.199 | 2.877 | 20.34× |
| batch | 1 | playwright-chrome | pass | yes | 914.99 | 1253.21 | 1.079 | 55.57× |
| batch | 1 | puppeteer-chrome | pass | yes | 512.392 | 2514.818 | 1.777 | 31.12× |
| parallel | 1 | puppeteer-chrome | pass | yes | 563.436 | 1091.649 | 1.647 | 29.84× |
| parallel | 1 | playwright-shell | pass | yes | 416.701 | 719.217 | 2.322 | 22.07× |
| parallel | 1 | shotium | pass | yes | 18.88 | 263.759 | 24.093 | 1.00× |
| parallel | 1 | puppeteer-shell | pass | yes | 417.778 | 1620.716 | 2.090 | 22.13× |
| parallel | 1 | playwright-chrome | pass | yes | 1001.315 | 1674.39 | 0.971 | 53.04× |
| parallel | 2 | playwright-shell | pass | yes | 569.401 | 1138.177 | 3.201 | 8.21× |
| parallel | 2 | shotium | pass | yes | 69.339 | 366.68 | 20.020 | 1.00× |
| parallel | 2 | puppeteer-shell | pass | yes | 568.003 | 1504.964 | 3.289 | 8.19× |
| parallel | 2 | playwright-chrome | pass | yes | 1737.009 | 3614.738 | 1.125 | 25.05× |
| parallel | 2 | puppeteer-chrome | pass | yes | 1018.287 | 1981.991 | 1.908 | 14.69× |
| parallel | 4 | shotium | pass | yes | 119.693 | 359.633 | 23.466 | 1.00× |
| parallel | 4 | puppeteer-shell | pass | yes | 910.517 | 1868.674 | 4.159 | 7.61× |
| parallel | 4 | playwright-chrome | pass | yes | 3273.797 | 5245.932 | 1.247 | 27.35× |
| parallel | 4 | puppeteer-chrome | pass | yes | 1363.115 | 2181.267 | 2.775 | 11.39× |
| parallel | 4 | playwright-shell | pass | yes | 915.256 | 2244.923 | 4.016 | 7.65× |
| reuse-page | 1 | playwright-shell | pass | no | 230.949 | 298.833 | 4.631 | N/A |
| reuse-page | 1 | puppeteer-chrome | pass | no | 244.578 | 544.207 | 4.130 | N/A |
| reuse-page | 1 | playwright-chrome | pass | no | 218.356 | 278.522 | 4.697 | N/A |
| reuse-page | 1 | puppeteer-shell | pass | no | 248.171 | 347.033 | 4.006 | N/A |
| resident | 1 | shotium | pass | yes | 970 | 1548 | 0.976 | 1.00× |
| resident | 1 | puppeteer-chrome | pass | yes | 2021 | 3125 | 0.462 | 2.08× |
| resident | 1 | playwright-shell | pass | yes | 1744 | 2060 | 0.570 | 1.80× |
| resident | 1 | puppeteer-shell | pass | yes | 1938 | 2181 | 0.512 | 2.00× |
| resident | 1 | playwright-chrome | pass | yes | 2689 | 3267 | 0.367 | 2.77× |
| faults | 1 | playwright-shell | pass | no | 32873.461 | 32873.461 | N/A | N/A |
| faults | 1 | puppeteer-chrome | pass | no | 26665.634 | 26665.634 | N/A | N/A |
| faults | 1 | shotium | pass | no | 5783.714 | 5783.714 | N/A | N/A |
| faults | 1 | playwright-chrome | pass | no | 34558.969 | 34558.969 | N/A | N/A |
| faults | 1 | puppeteer-shell | pass | no | 17179.297 | 17179.297 | N/A | N/A |
| soak | 4 | shotium | pass | yes | 62.727 | 411.397 | 32.604 | 1.00× |
| soak | 4 | playwright-shell | pass | yes | 546.145 | 1706.897 | 7.108 | 8.71× |
| soak | 4 | puppeteer-shell | pass | yes | 632.683 | 1664.561 | 6.014 | 10.09× |
| soak | 4 | playwright-chrome | pass | yes | 2996.417 | 5787.592 | 1.358 | 47.77× |
| soak | 4 | puppeteer-chrome | pass | yes | 1388.372 | 5513.098 | 2.740 | 22.13× |

## darwin-arm64

Scenario groups ran on separate native runners; every engine comparison remains within one shard and one runner.

### Within-platform ranking

Relative elapsed time is normalized to Shotium = 1.000 in each eligible cell; **lower is better**. The score is the geometric mean within this platform only. A formal rank is awarded only to engines covering every comparable platform cell; partial coverage remains visible but is not ranked. Tied cell winners each receive one win.

Conclusion: shotium ranks first on this platform at 1.000× normalized elapsed time across 8 eligible cell(s), with 8 win(s).

| rank | engine | geometric mean relative time | eligible scenarios | eligible cells / platform cells | wins |
|--:|:--|--:|--:|--:|--:|
| 1 | shotium | 1.000× | 6 | 8 / 8 | 8 |
| 2 | playwright-shell | 13.053× | 6 | 8 / 8 | 0 |
| 3 | puppeteer-chrome | 28.040× | 6 | 8 / 8 | 0 |
| not ranked (partial coverage) | puppeteer-shell | 21.969× | 5 | 7 / 8 | 0 |
| not ranked (partial coverage) | playwright-chrome | 28.227× | 4 | 5 / 8 | 0 |

<details><summary>Coverage audit</summary>

- shotium: `batch/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `warm/c1`
- playwright-shell: `batch/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `warm/c1`
- puppeteer-chrome: `batch/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `resident/c1`, `warm/c1`
- puppeteer-shell: `batch/c1`, `cold-settled/c1`, `lifecycle/c1`, `parallel/c1`, `parallel/c2`, `parallel/c4`, `warm/c1`
- playwright-chrome: `batch/c1`, `cold-settled/c1`, `parallel/c1`, `parallel/c2`, `warm/c1`

</details>

| engine | availability | reason / binary architecture |
|:--|:--|:--|
| shotium | noisy | arm64; /Users/runner/work/shotium/shotium/apps/benchmark/node_modules/.pnpm/@pixel.js+shotium-darwin-arm64@0.15.0/node_modules/@pixel.js/shotium-darwin-arm64/shotium.node |
| puppeteer-shell | noisy | arm64; /Users/runner/.cache/puppeteer/chrome-headless-shell/mac_arm-152.0.7977.42/chrome-headless-shell-mac-arm64/chrome-headless-shell |
| puppeteer-chrome | noisy | arm64; /Users/runner/.cache/puppeteer/chrome/mac_arm-152.0.7977.42/chrome-mac-arm64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing |
| playwright-shell | noisy | arm64; /Users/runner/Library/Caches/ms-playwright/chromium_headless_shell-1234/chrome-headless-shell-mac-arm64/chrome-headless-shell |
| playwright-chrome | fail | arm64; /Users/runner/Library/Caches/ms-playwright/chromium-1234/chrome-mac-arm64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing |

| scenario | c | engine | status | ranked | p50 ms | worst ms | throughput/s | vs Shotium |
|:--|--:|:--|:--|:--|--:|--:|--:|--:|
| cold | 1 | playwright-chrome | pass | no | 3870 | 5770 | 0.243 | N/A |
| cold | 1 | puppeteer-chrome | noisy | no | 4480 | 7143 | 0.222 | N/A |
| cold | 1 | puppeteer-shell | noisy | no | 1110 | 1869 | 0.778 | N/A |
| cold | 1 | playwright-shell | noisy | no | 1462.5 | 1998 | 0.681 | N/A |
| cold | 1 | shotium | noisy | no | 112 | 175 | 8.559 | N/A |
| cold-settled | 1 | puppeteer-chrome | pass | yes | 476.759 | 587.138 | 2.163 | 54.34× |
| cold-settled | 1 | playwright-chrome | pass | yes | 261.159 | 770.092 | 2.852 | 29.77× |
| cold-settled | 1 | playwright-shell | pass | yes | 229.345 | 309.053 | 4.176 | 26.14× |
| cold-settled | 1 | puppeteer-shell | pass | yes | 287.499 | 410.583 | 3.213 | 32.77× |
| cold-settled | 1 | shotium | pass | yes | 8.774 | 16.917 | 103.500 | 1.00× |
| lifecycle | 1 | puppeteer-chrome | pass | yes | 2220.591 | 3217.244 | 0.450 | 32.79× |
| lifecycle | 1 | playwright-shell | pass | yes | 849.1 | 1176.237 | 1.184 | 12.54× |
| lifecycle | 1 | puppeteer-shell | pass | yes | 1004.464 | 1335.761 | 0.983 | 14.83× |
| lifecycle | 1 | shotium | pass | yes | 67.718 | 105.662 | 14.806 | 1.00× |
| lifecycle | 1 | playwright-chrome | fail | no | 3801.387 | 3926.12 | N/A | N/A |
| warm | 1 | shotium | pass | yes | 4.919 | 8.004 | 179.232 | 1.00× |
| warm | 1 | puppeteer-shell | pass | yes | 268.194 | 354.713 | 3.640 | 54.52× |
| warm | 1 | puppeteer-chrome | pass | yes | 348.752 | 476.509 | 2.920 | 70.90× |
| warm | 1 | playwright-shell | pass | yes | 168.598 | 312.302 | 5.615 | 34.27× |
| warm | 1 | playwright-chrome | pass | yes | 224.574 | 305.526 | 4.382 | 45.65× |
| batch | 1 | puppeteer-shell | pass | yes | 281.895 | 649.637 | 3.316 | 31.92× |
| batch | 1 | shotium | pass | yes | 8.83 | 263.813 | 31.954 | 1.00× |
| batch | 1 | playwright-shell | pass | yes | 191.236 | 425.844 | 4.815 | 21.66× |
| batch | 1 | playwright-chrome | pass | yes | 243.888 | 2194.025 | 2.872 | 27.62× |
| batch | 1 | puppeteer-chrome | pass | yes | 473.558 | 1847.298 | 1.850 | 53.63× |
| parallel | 1 | puppeteer-chrome | pass | yes | 397.898 | 1882.324 | 2.088 | 41.30× |
| parallel | 1 | playwright-shell | pass | yes | 175.565 | 444.539 | 5.244 | 18.22× |
| parallel | 1 | shotium | pass | yes | 9.634 | 265.732 | 32.504 | 1.00× |
| parallel | 1 | puppeteer-shell | pass | yes | 225.659 | 456.164 | 4.244 | 23.42× |
| parallel | 1 | playwright-chrome | pass | yes | 269.029 | 1474.59 | 3.073 | 27.92× |
| parallel | 2 | playwright-shell | pass | yes | 248.363 | 532.535 | 7.131 | 11.27× |
| parallel | 2 | shotium | pass | yes | 22.036 | 270.137 | 35.348 | 1.00× |
| parallel | 2 | puppeteer-shell | pass | yes | 299.356 | 665.211 | 6.078 | 13.58× |
| parallel | 2 | playwright-chrome | pass | yes | 376.769 | 3152.727 | 3.658 | 17.10× |
| parallel | 2 | puppeteer-chrome | pass | yes | 656.527 | 1732.626 | 2.806 | 29.79× |
| parallel | 4 | shotium | pass | yes | 53.365 | 419.16 | 33.767 | 1.00× |
| parallel | 4 | puppeteer-shell | pass | yes | 489.567 | 1008.132 | 7.955 | 9.17× |
| parallel | 4 | playwright-chrome | fail | no | 544.481 | 3865.618 | 1.528 | N/A |
| parallel | 4 | puppeteer-chrome | pass | yes | 1263.037 | 2776.72 | 2.999 | 23.67× |
| parallel | 4 | playwright-shell | pass | yes | 499.517 | 1439.214 | 7.176 | 9.36× |
| reuse-page | 1 | playwright-shell | pass | no | 118.977 | 279.453 | 8.346 | N/A |
| reuse-page | 1 | puppeteer-chrome | pass | no | 173.93 | 242.505 | 5.601 | N/A |
| reuse-page | 1 | playwright-chrome | pass | no | 109.717 | 169.348 | 8.706 | N/A |
| reuse-page | 1 | puppeteer-shell | pass | no | 151.474 | 237.725 | 6.624 | N/A |
| resident | 1 | shotium | pass | yes | 538 | 664 | 1.953 | 1.00× |
| resident | 1 | puppeteer-chrome | pass | yes | 1042 | 1974 | 0.824 | 1.94× |
| resident | 1 | playwright-shell | pass | yes | 969 | 1092 | 1.044 | 1.80× |
| resident | 1 | puppeteer-shell | noisy | no | 13073.296 | 13073.296 | N/A | N/A |
| resident | 1 | playwright-chrome | noisy | no | N/A | N/A | N/A | N/A |
| faults | 1 | playwright-shell | pass | no | 18461.431 | 18461.431 | N/A | N/A |
| faults | 1 | puppeteer-chrome | pass | no | 29139.602 | 29139.602 | N/A | N/A |
| faults | 1 | shotium | pass | no | 8984.524 | 8984.524 | N/A | N/A |
| faults | 1 | playwright-chrome | noisy | no | 11280.653 | 11280.653 | N/A | N/A |
| faults | 1 | puppeteer-shell | pass | no | 16549.026 | 16549.026 | N/A | N/A |
| soak | 4 | shotium | noisy | no | N/A | N/A | N/A | N/A |
| soak | 4 | playwright-shell | noisy | no | N/A | N/A | N/A | N/A |
| soak | 4 | puppeteer-shell | noisy | no | N/A | N/A | N/A | N/A |
| soak | 4 | playwright-chrome | noisy | no | N/A | N/A | N/A | N/A |
| soak | 4 | puppeteer-chrome | pass | no | 975.686 | 4462.778 | 3.875 | N/A |

