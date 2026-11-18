# Contributing

Contributions must satisfy two conditions. Submitting one means you agree
to both.

## 1. Developer Certificate of Origin (DCO)

Every commit must carry a `Signed-off-by:` line (`git commit -s`),
certifying the [Developer Certificate of Origin](https://developercertificate.org/):
you wrote the change or otherwise have the right to submit it.

## 2. Contributor license grant (relicensing consent)

You keep the copyright on your contribution. By submitting it, you grant
the project maintainer a perpetual, worldwide, non-exclusive, irrevocable,
royalty-free license to use, reproduce, modify, distribute, sublicense,
and **relicense** your contribution as part of this project.

Why: Rainyday moved from Apache-2.0 to MIT (see `LICENSE`) on 2026-11-17,
and the project must be able to change its licence again without
tracking down every past contributor. This is a license grant, not a
copyright transfer.

## Practical rules

- Follow `PROVENANCE.md`: no translated code; third-party code only in its
  own directory, under a licence that allows it, with the commit message
  saying where it came from and under what licence.
- Each feature comes with a test in `user/` that passes on Linux and on
  both kernels (gcc and pxx builds); see `README.md` for the recipes.
