#pragma once

#include "builder/contracts/text.hpp"

#include <string>
#include <utility>
#include <variant>

namespace builder::contracts {

enum class EditErrorCode {
    StaleRevision,
    InvalidRange,
    UnknownDocument,
    NothingToUndo,
    NothingToRedo,
};

struct EditError {
    EditErrorCode code = EditErrorCode::StaleRevision;
    DocumentVersion actualVersion{};
    std::string message;
};

template <typename T, typename E = EditError>
struct Result {
    std::variant<T, E> storage;

    static Result ok(T value) { return Result{std::move(value)}; }
    static Result err(E error) { return Result{std::move(error)}; }

    bool isOk() const noexcept { return std::holds_alternative<T>(storage); }
    bool isErr() const noexcept { return std::holds_alternative<E>(storage); }
    const T& value() const { return std::get<T>(storage); }
    T& value() { return std::get<T>(storage); }
    const E& error() const { return std::get<E>(storage); }
};

} // namespace builder::contracts
