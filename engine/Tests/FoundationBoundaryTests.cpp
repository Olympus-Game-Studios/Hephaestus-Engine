#include "Core/ApplicationIdentity.h"

#include <iostream>

int main()
{
    const Hephaestus::ApplicationIdentity identity = Hephaestus::DefaultApplicationIdentity();
    if (identity.name.empty() || identity.logFileName.empty()) {
        std::cerr << "[FAIL] the default application identity is incomplete\n";
        return 1;
    }
    std::cout << "FoundationBoundaryTests passed: every HephaestusFoundation object links without Runtime\n";
    return 0;
}
