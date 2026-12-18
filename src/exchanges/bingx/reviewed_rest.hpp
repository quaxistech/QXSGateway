#pragma once
#include "catalog/catalog.hpp"

namespace quaxis::gateway::bingx {
    inline void apply_rest_review(catalog::Trust& trust){
        using catalog::Coverage;
        using catalog::ReviewedOperation;
        trust.reviewed_errors_sha256="4f53cda18c2baa0c0354bb5f9a3ecbe5ed12ab4d8e11ba873c2f11161202b945";
        trust.reviewed.emplace("bingx.swap.market.time",ReviewedOperation{Coverage::live_verified,
            "0454e5ce9ea2a6d110c63c1661ecb7d8dcf84a871fbd1466d8a38261ff568cd7",
            "cce55d872c61e11330873ca0e2c861aae0b780787bd825f9ae6e8ccfd4998749",{
                {"empty-request.json","7cce9970b1299f7789482edd63b456ed5edd6cb79dd6d9be98e076866db957e5"},
                {"rest-error.json","90fadd48716cd7f7295222388c32a01402d88076e0898a438025fce3651fe673"},
                {"time-success.json","75e2d42387215347ade3baa9adf4dde5949091dd63601a13f9dbb9eec574b125"},
            }});
        trust.reviewed.emplace("bingx.swap.market.contracts",ReviewedOperation{Coverage::live_verified,
            "3159f4f2f2c08544753637a8acff5e09c580be5980eea2dc483777ddb8f7a160",
            "cce55d872c61e11330873ca0e2c861aae0b780787bd825f9ae6e8ccfd4998749",{
                {"contracts-request.json","905e400885578f054aadd5a7265613efa476aae52c37dfbfa8faf63f66ae2af2"},
                {"contracts-success.json","27b99bc29fd253764cfa689cc069bfdfed2589a5d57309bdadedbf453ecb6922"},
                {"rest-error.json","90fadd48716cd7f7295222388c32a01402d88076e0898a438025fce3651fe673"},
            }});
        trust.reviewed.emplace("bingx.swap.market.ticker",ReviewedOperation{Coverage::live_verified,
            "dec88f3455bf47fc7d583d0490e8eb35d10cfed05cae9185e25882e7e7a1ea23",
            "cce55d872c61e11330873ca0e2c861aae0b780787bd825f9ae6e8ccfd4998749",{
                {"rest-error.json","90fadd48716cd7f7295222388c32a01402d88076e0898a438025fce3651fe673"},
                {"ticker-request.json","572b0e995b70db37c5952587c479aedd63e9fa563d4d9f37a7451f7a0aff7b45"},
                {"ticker-success.json","45ce2eed9adf23c5f4cc12c56bde536cf1acc6595a423528ed16c0839cb3b063"},
            }});
        trust.reviewed.emplace("bingx.swap.market.book-ticker",ReviewedOperation{Coverage::live_verified,
            "f2fa571f2a7a1f7462031b5ad6f5aa2cfcb0e1a1dd06445eafe33c52af15e704",
            "cce55d872c61e11330873ca0e2c861aae0b780787bd825f9ae6e8ccfd4998749",{
                {"book-ticker-request.json","3f2f9d3594dc7c12a10acdc2c0116dbcc7407ff51332406ddce98c0ecf509dd8"},
                {"book-ticker-success.json","8f97df7f4197dc7f0bd42edfab524b1f7553ac938d8f413d897f7e1c621be683"},
                {"rest-error.json","90fadd48716cd7f7295222388c32a01402d88076e0898a438025fce3651fe673"},
            }});
        trust.reviewed.emplace("bingx.swap.market.klines",ReviewedOperation{Coverage::live_verified,
            "2ee2fed10fc731c65adb73ec239f75be8ac89abfca8bcf7121f9c8be3c481fba",
            "3c13fa7961842edbf9cdbe20e97909f6cf1d37e3887482da06b1dd243e847cc2",{
                {"klines-request.json","d372a910c68d2fee78af80fc538ea4aad78351a6b4cdeb1c5d18ee60c7c7621a"},
                {"klines-success.json","81608ab92d488a0bbbfa022c6ed5e52596b35915c8ce218dd794d2fefc13ea23"},
                {"rest-error.json","90fadd48716cd7f7295222388c32a01402d88076e0898a438025fce3651fe673"},
            }});
    }
}
