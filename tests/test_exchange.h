// ----- Test helpers for the Exchange ---------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  tests/exchange_tests.cpp and tests/submit_tests.cpp.
//
// Function: An Exchange whose events are collected in a list, so a test can check
//           both a command's reply and what was announced, plus two small helpers
//           for looking inside an event.
// ---------------------------------------------------------------------------------

#pragma once

#include <variant>
#include <vector>

#include "exchange.h"
#include "messages.h"

// An Exchange whose events are collected in a list, so a test can look at them.
struct TestExchange {
    std::vector<Event> events;
    Exchange exchange{[this](const Event& event) { events.push_back(event); }};
};

// The body of an event as one kind, for example bodyAs<Deposited>(event).
template <typename Body>
const Body& bodyAs(const Event& event) {
    return std::get<Body>(event.body);
}

// Is the event of this kind?
template <typename Body>
bool isKind(const Event& event) {
    return std::holds_alternative<Body>(event.body);
}
