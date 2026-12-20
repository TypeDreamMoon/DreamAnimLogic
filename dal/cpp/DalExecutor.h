// Native DAL extension ABI. Optional, generated once in the module that owns the logic.
#pragma once

#include "CoreMinimal.h"
#include "DalExecutor.generated.h"

UENUM()
enum class EDalOrder : uint8 { Before, Replace, After };

struct FDalExecutorField
{
	FName Name;
	double Value;
	bool CanRead;
	bool CanWrite;
	bool Dirty = false;
	void* Target;
	double (*Load)(void*);
	bool (*Valid)(double);
	void (*Store)(void*, double);

	template<typename T>
	FDalExecutorField(FName InName, T& Source, bool Read, bool Write)
		: Name(InName), Value(double(Source)), CanRead(Read), CanWrite(Write), Target(&Source)
	{
		Valid = [](double X)
		{
			if (!FMath::IsFinite(X)) return false;
			if constexpr (std::is_same_v<T, bool>) return X == 0.0 || X == 1.0;
			else if constexpr (std::is_same_v<T, int32>) return X >= MIN_int32 && X <= MAX_int32 && X == double(int32(X));
			else if constexpr (std::is_same_v<T, float>) return FMath::Abs(X) <= MAX_flt;
			else return true;
		};
		Load = [](void* Ptr) { return double(*static_cast<T*>(Ptr)); };
		Store = [](void* Ptr, double X) { *static_cast<T*>(Ptr) = static_cast<T>(X); };
	}
};

struct FDalExecutorList;

// A short-lived, capability-checked scalar view. Writes are staged until the kernel succeeds.
class FDalExecutorFrame
{
	friend struct FDalExecutorList;
	TArrayView<FDalExecutorField> Fields;
	const TArray<FName>& Reads;
	const TArray<FName>& Writes;
	bool Valid = true;
	FDalExecutorFrame(TArrayView<FDalExecutorField> Data, const TArray<FName>& InReads,
		const TArray<FName>& InWrites, float Dt) : Fields(Data), Reads(InReads), Writes(InWrites), DeltaSeconds(Dt) {}
public:
	const float DeltaSeconds;
	bool Read(FName Name, double& Value)
	{
		for (const auto& Field : Fields)
			if (Field.Name == Name && Field.CanRead && Reads.Contains(Name))
			{
				Value = Field.Value;
				return true;
			}
		Valid = false;
		return false;
	}

	bool Write(FName Name, double Value)
	{
		for (auto& Field : Fields)
			if (Field.Name == Name && Field.CanWrite && Writes.Contains(Name) && Field.Valid(Value))
			{
				Field.Value = Value;
				Field.Dirty = true;
				return true;
			}
		Valid = false;
		return false;
	}
};

using FDalKernel = TFunction<bool(FDalExecutorFrame&)>;

UCLASS(Abstract, EditInlineNew, DefaultToInstanced)
class @API@UDalExecutor : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY(EditAnywhere, Category="DAL")
	bool bEnabled = true;
	UPROPERTY(EditAnywhere, Category="DAL")
	FName Point = TEXT("AfterUpdate");
	UPROPERTY(EditAnywhere, Category="DAL")
	EDalOrder Order = EDalOrder::After;
	UPROPERTY(EditAnywhere, Category="DAL")
	int32 Priority = 0;
	UPROPERTY(EditAnywhere, Category="DAL")
	TArray<FName> Reads;
	UPROPERTY(EditAnywhere, Category="DAL")
	TArray<FName> Writes;

	// Called on the game thread. Capture immutable parameters by value, never UObject pointers.
	virtual FDalKernel MakeKernel() const { return {}; }
};

USTRUCT()
struct @API@FDalExecutorList
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, Instanced, Category="DAL")
	TArray<TObjectPtr<UDalExecutor>> Instances;

	void Register(UDalExecutor* Entry)
	{
		check(IsInGameThread());
		if (IsValid(Entry)) Instances.AddUnique(Entry);
	}
	void Unregister(UDalExecutor* Entry)
	{
		check(IsInGameThread());
		Instances.Remove(Entry);
	}

	// Snapshot the list before evaluating. Never invoke a UObject from the animation worker.
	void Prepare()
	{
		check(IsInGameThread());
		Plan.Reset();
		for (const UDalExecutor* Entry : Instances)
		{
			if (!IsValid(Entry) || !Entry->bEnabled || Entry->Point.IsNone()) continue;
			FDalKernel Callback = Entry->MakeKernel();
			if (Callback)
				Plan.Add(FStep{Entry->Point, Entry->Order, Entry->Priority, Entry->Reads, Entry->Writes, MoveTemp(Callback)});
		}
		Plan.StableSort([](const FStep& A, const FStep& B) { return A.Priority < B.Priority; });
	}
	bool Has(FName Point) const
	{
		return Plan.ContainsByPredicate([Point](const FStep& S) {return S.Point == Point;});
	}

	bool Run(FName Point, EDalOrder Order, float Dt, std::initializer_list<FDalExecutorField> Args) const
	{
		for (const FStep& S : Plan)
		{
			if (S.Point != Point || S.Order != Order) continue;
			TArray<FDalExecutorField, TInlineAllocator<32>> Local;
			Local.Append(Args.begin(), int32(Args.size()));
			for (auto& F : Local) F.Value = F.Load(F.Target);
			FDalExecutorFrame Frame(MakeArrayView(Local), S.Reads, S.Writes, Dt);
			if (!S.Apply(Frame) || !Frame.Valid) continue;
			// Replacing a fallback is all-or-nothing. One successful replacement owns it.
			if (Order == EDalOrder::Replace && Local.ContainsByPredicate(
				[](const FDalExecutorField& F) { return F.CanWrite && !F.Dirty; })) continue;
			for (const auto& F : Local)
				if (F.Dirty) F.Store(F.Target, F.Value);
			if (Order == EDalOrder::Replace) return true;
		}
		return false;
	}
private:
	struct FStep
	{
		FName Point;
		EDalOrder Order;
		int32 Priority;
		TArray<FName> Reads;
		TArray<FName> Writes;
		FDalKernel Apply;
	};
	TArray<FStep> Plan;
};
