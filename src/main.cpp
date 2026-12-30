// ----- Interactive command-line front end for the order book ---------------------
// ---------------------------------------------------------------------------------
// Used by:  built as the `main` target in CMakeLists.txt and run by hand.
//
// Function: Runs a menu loop to add and cancel orders and to show the book, the
//           trades and the analytics. Checks the user's input, then hands
//           everything to OrderBook; it contains no matching logic.
// ---------------------------------------------------------------------------------

#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include "orderbook.h"

using namespace std;

// ---------------------------------------------------------------------------------
// Reading input

// Prompt until the user enters a valid value. Returns nullopt on end of input (EOF),
// so a closed stdin or bad input can never spin the menu loop forever.
template <typename T>
optional<T> readValue(const string& prompt) {
    while (true) {
        cout << prompt << flush;
        T value;
        if (cin >> value) return value;
        if (cin.eof()) return nullopt;
        cin.clear(); // recover from a failed parse, then discard the rest of the line
        cin.ignore(numeric_limits<streamsize>::max(), '\n');
        cout << "Invalid input, please try again." << endl;
    }
}

// Same as readValue, but only accepts the two given choices (1 or 2)
optional<int> readChoice(const string& prompt) {
    while (auto v = readValue<int>(prompt)) {
        if (*v == 1 || *v == 2) return v;
        cout << "Please enter 1 or 2." << endl;
    }
    return nullopt;
}

// ---------------------------------------------------------------------------------
// Adding orders

static const char* describe(AddStatus status) {
    switch (status) {
        case AddStatus::INVALID_PRICE:    return "price must be greater than 0";
        case AddStatus::INVALID_QUANTITY: return "quantity must be greater than 0";
        case AddStatus::DUPLICATE_ID:     return "an order with this ID is already on the book";
        default:                          return "";
    }
}

static void addOrderFromInput(OrderBook& orderBook) {
    auto id = readValue<int>("Order ID: ");
    if (!id) return;
    auto sideChoice = readChoice("Side (1=BUY, 2=SELL): ");
    if (!sideChoice) return;
    auto typeChoice = readChoice("Type (1=LIMIT, 2=MARKET): ");
    if (!typeChoice) return;

    OrderSide side = (*sideChoice == 1) ? OrderSide::BUY : OrderSide::SELL;
    OrderType type = (*typeChoice == 1) ? OrderType::LIMIT : OrderType::MARKET;

    double price = 0.0;
    if (type == OrderType::LIMIT) {
        auto p = readValue<double>("Price: ");
        if (!p) return;
        price = *p;
    }
    auto quantity = readValue<int64_t>("Order Quantity: ");
    if (!quantity) return;

    AddResult result = orderBook.addOrder(Order(*id, side, toTicks(price), *quantity, type));
    if (!result.accepted()) {
        cout << "Order rejected: " << describe(result.status) << endl;
    } else {
        cout << "Order accepted: filled " << result.filledQty << ", "
             << (type == OrderType::LIMIT ? "resting " : "cancelled ") << result.remainingQty << endl;
    }
}

// ---------------------------------------------------------------------------------
// Main menu

int main() {
    OrderBook orderBook;

    while (true) {
        cout << "\nWhat do you want to do?" << endl;
        cout << "1. Add order" << endl;
        cout << "2. Cancel order" << endl;
        cout << "3. Show book" << endl;
        cout << "4. Show trades" << endl;
        cout << "5. Show analytics" << endl;
        cout << "6. Quit" << endl;

        auto choice = readValue<int>("Enter choice: ");
        if (!choice || *choice == 6) break;

        if (*choice == 1) {
            addOrderFromInput(orderBook);
        } else if (*choice == 2) {
            auto id = readValue<int>("Enter the ID of the order you would like to cancel: ");
            if (!id) break;
            cout << (orderBook.cancelOrder(*id) ? "Order cancelled" : "Order not found") << endl;
        } else if (*choice == 3) {
            orderBook.showOrderBook();
        } else if (*choice == 4) {
            orderBook.showTrades();
        } else if (*choice == 5) {
            orderBook.analytics.displaySummary(orderBook.getBestBid(), orderBook.getBestAsk());
        } else {
            cout << "Unknown option." << endl;
        }
    }
    return 0;
}
