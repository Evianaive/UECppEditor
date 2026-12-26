#pragma once

#include "CppLanguageService.h"

class FCppLanguageServiceProvider final : public ICppLanguageServiceProvider
{
public:
    virtual bool IsAvailable() const override;
    virtual TUniquePtr<ICppLanguageSession> CreateSession(const FString& Workspace) override;
};
