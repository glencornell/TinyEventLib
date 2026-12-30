# TinyEventLib V2 coding standard

This standard applies to first-party C++23 headers and implementation files,
tests (including test helpers and consumer tests), examples, benchmarks and new
documentation snippets. Generated code, third-party code and historical V1
revisions are not migration targets. Read the [API contracts](contracts.md)
before changing runtime behavior.

## Function declarations

Use explicit trailing return types for named functions, including `void`
functions, accessors, free functions, operators, templates and overrides.
Use the same form in matching declarations and definitions.

```cpp
[[nodiscard]] auto run() -> result<void>;
[[nodiscard]] auto sender() const noexcept -> submission_handle;
auto shutdown() noexcept -> void override;
auto operator=(const registration&) -> registration& = delete;
```

Put attributes and specifiers before `auto`, cv/ref qualifiers and
`noexcept` after parameters, and `override`, `final`, a trailing
requires-clause (when applicable), or a pure/defaulted/deleted specifier
after the trailing type, in their grammatically valid order. Break a long
signature before the trailing return type or across parameter lines using
the existing four-space continuation style. Do not reformat unrelated code.

The function name precedes the return type, making declarations easier to
scan, and a trailing type can refer to named parameters and class-scope
types in out-of-class definitions. This is a source spelling convention,
not a performance or allocation optimization.

### Exceptions and deductions

- Constructors, destructors and conversion operators have their required
  C++ syntax; they do not have a separately specified return type.
- A defaulted three-way comparison may retain deduced `auto` so its comparison
  category follows its members. For example, the existing `registration_id`
  comparison is intentionally defaulted.
- Small lambdas may use implicit return deduction; when an explicit type is
  needed, use trailing return syntax. Internal generic named functions may
  deduce their return type where the deduced contract is intentional.
  Prefer explicit return types for other named functions, especially public
  APIs; use `decltype(auto)` only for intentional reference/value-category
  preservation. Review deduction choices manually.
- Function-pointer aliases and callable type signatures (e.g. a
  `std::move_only_function<void()>`) are types, not named function
  declarations, and keep normal type syntax.
- If a future macro or an unusual declarator cannot safely use trailing syntax,
  document the specific reason at the declaration; use a narrowly scoped
  `NOLINT(modernize-use-trailing-return-type)` only when necessary.

## API contracts, ownership and generic code

- The canonical namespace is `tinyevent`; the optional shorthand `tv` is
  introduced explicitly by `<tinyevent/tv.hpp>`, never transitively by other
  public headers. Preserve existing V2 naming and use descriptive identifiers.
- Express recoverable runtime failures as `result<T>` (the library's
  `std::expected<T, std::error_code>` alias), not unchecked status values.
  Mark results and handles whose omission is likely a bug with `[[nodiscard]]`;
  handle results or explicitly explain intentionally discarded results.
- Use RAII for owned resources and scoped registrations. Prefer values or
  `std::unique_ptr` for exclusive ownership, `std::shared_ptr` where ownership
  is genuinely shared and `std::weak_ptr` for non-owning observations of
  shared state. Do not add allocations or shared ownership simply for style.
  Preserve explicit borrowed-resource, thread and bounded-profile contracts.
- Specify `noexcept` only when all supported paths meet that contract.
  Prefer concepts/requires clauses over new SFINAE machinery; use standard
  C++23 facilities rather than custom wrappers when they meet the requirements.
- Keep implementation-only types in `detail`. Do not introduce a Qt
  compatibility layer or broaden the supported platform surface for style.

These guidelines describe how to write and review new code. A style-only
migration must not change signatures' types, overload resolution, exception
specifications, API behavior, resource lifetime or allocation characteristics.
Functional changes require separate justification, review and tests.

## Tooling and review

CI enforces trailing return syntax using Clang-Tidy 19
(`modernize-use-trailing-return-type`, configured as an error in
[.clang-tidy](../.clang-tidy)). The check uses the Clang 19/GCC 14 C++23
compilation database rather than a text search. It is not a general API-design
or formatter gate. Some constructs or deduction choices need human review;
this check does not enforce every policy above, and automated fixes should
be inspected for type lookup and qualifier placement.

On a supported Linux development host install Clang 19, Clang-Tidy 19,
GCC 14/libstdc++ 14 and CMake, then run:

```sh
bash tools/check-style.sh
```

The script configures separate runtime and source-embedded consumer builds,
checks first-party sources and standalone header probes, and verifies the
lint rule with positive and negative controls. It never rewrites sources.
Optionally pass a different build directory or set `STYLE_JOBS`,
`CXX`, `CLANG_TIDY` or `GCC_INSTALL_DIR` to equivalent supported tools.
Clang-Tidy is a developer/CI dependency only; ordinary CMake builds and
installed consumers do not need it.

For style migrations, keep the syntax-only source diff separate from
documentation/lint configuration and behavioral work. Run existing
warnings-as-errors builds, conformance, header/nodiscard, package and
sanitizer checks on the resulting revision.
