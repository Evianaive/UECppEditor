#pragma once

#include "Async/Future.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/Atomic.h"

// Polled on the client thread. Scanning, UBT, validation and publication run on a worker.
class FCompilationDatabase
{
public:
    struct FResult
    {
        FString Generation;
        FString Message;
        bool bRetry = false;
    };

    explicit FCompilationDatabase(const FString& InWorkspace);
    ~FCompilationDatabase();

    TOptional<FResult> Tick();

private:
    FString Workspace;
    FString HostProject;
    FString HostEngine;
    TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancelled;
    TFuture<FResult> Pending;
    double PollInterval = 60.0;
    double CheckAt = 0.0;
};
