# Fault-injection catalogs

From the repository root, run the public-tool and SpyGlass-class structural
catalogs against a built executable.

```sh
python3 tests/fault_injection/run.py build/svlens
```

The runner uses the Python standard library and supports `--jobs N`. Each
case compiles its mutant and control separately through the conn and CDC
commands. A case passes when the mutant gains a diagnostic compared with
its control. Cases with `expected_finding` require that specific rule and
severity where applicable. With `require_clean_control`, the control must
also have zero findings for that rule and severity. A missing report fails
the run. The designated
elaboration-error case requires the control to compile successfully.

The catalogs record reference-tool commands and exclusions. Paths in
`public.json` and `spyglass.json` are relative to this directory. Entries
without fixtures document non-executable rules and are excluded from the
reported count. CI runs both catalogs in the build-and-test job.
