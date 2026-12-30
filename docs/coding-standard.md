# Coding standard

- C++23; four-space indentation; descriptive lower_snake_case identifiers.
  Prefer standard facilities over speculative abstractions.
- Use explicit trailing return types for named functions (including
  operators, templates, accessors and void); match declarations/definitions.

```cpp
[[nodiscard]] auto run() -> result<void>;
auto shutdown() noexcept -> void override;
auto operator=(const registration&) -> registration& = delete;
```

  Constructors, destructors and conversion operators retain required syntax.
  Deduced generic functions, defaulted comparisons and small lambdas may
  use deduction; explicit lambda returns trail. Callable type aliases are
  types, not declarations. Justify narrow lint exceptions at the declaration.

- Use `result<T>` for recoverable runtime errors; `[[nodiscard]]` for
  meaningful results and scoped handles. Check results or explain deliberate
  discard. Capture errno immediately; no unconditional runtime diagnostics.
- Prefer values/exclusive RAII ownership, shared ownership only where needed,
  explicit borrowing and lifetime contracts. Specify const, explicit and
  noexcept where true. Avoid unnecessary allocation.
- Keep headers self-contained, detail types private and developer options
  private to project targets. Do not change behavior in syntax-only edits.

Run `bash tools/check-style.sh` with Clang-Tidy 19, Clang 19 and GCC 14.
The configuration checks trailing returns; it does not format code or
replace design review. See [contributing](../CONTRIBUTING.md).
