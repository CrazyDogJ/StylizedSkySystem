// Fill out your copyright notice in the Description page of Project Settings.


#include "StylizedSkyWeatherData.h"

#include "NiagaraComponent.h"
#include "NiagaraSystem.h"

static FName GetUserParameterName(const FString& Key)
{
	return FName(Key.StartsWith(TEXT("User.")) ? Key : TEXT("User.") + Key);
}

// Restore only keys owned by the outgoing preset. Blueprints can drive other user parameters.
static void RestoreWeatherParameter(UNiagaraComponent* Component, const FNiagaraTypeDefinition& Type, const FString& Key)
{
	const FName Name = GetUserParameterName(Key);
	auto& Store = Component->GetOverrideParameters();
	const bool bPosition = Type == FNiagaraTypeDefinition::GetVec3Def() && Store.GetPositionParameterValue(Name);
	const FNiagaraVariable Variable(bPosition ? FNiagaraTypeDefinition::GetPositionDef() : Type, Name);
#if WITH_EDITOR
	Component->RemoveParameterOverride(Variable);
#else
	const auto& Defaults = Component->GetAsset()->GetExposedParameters();
	if (bPosition && Defaults.GetPositionParameterValue(Name))
	{
		Store.SetPositionParameterValue(*Defaults.GetPositionParameterValue(Name), Name);
	}
	else if (const uint8* Value = Defaults.GetParameterData(Variable))
	{
		Store.SetParameterData(Value, Variable);
	}
	else
	{
		Store.RemoveParameter(Variable);
	}
#endif
}

void FWeatherNiagaraSettings::ApplyNiagaraSettings(UNiagaraComponent* NiagaraComponent, const FWeatherNiagaraSettings* Previous) const
{
	if (NiagaraComponent && WeatherNiagaraSystem)
	{
		NiagaraComponent->DeactivateImmediate();
		if (NiagaraComponent->GetAsset() == WeatherNiagaraSystem)
		{
			if (Previous && Previous->WeatherNiagaraSystem == WeatherNiagaraSystem)
			{
				auto RestoreRemoved = [NiagaraComponent](const auto& Old, const auto& Current, const FNiagaraTypeDefinition& Type)
				{
					for (const auto& Entry : Old)
					{
						if (!Current.Contains(Entry.Key))
						{
							RestoreWeatherParameter(NiagaraComponent, Type, Entry.Key);
						}
					}
				};
				RestoreRemoved(Previous->WeatherNiagaraOverrideFloat, WeatherNiagaraOverrideFloat, FNiagaraTypeDefinition::GetFloatDef());
				RestoreRemoved(Previous->WeatherNiagaraOverrideInt, WeatherNiagaraOverrideInt, FNiagaraTypeDefinition::GetIntDef());
				RestoreRemoved(Previous->WeatherNiagaraOverrideVector, WeatherNiagaraOverrideVector, FNiagaraTypeDefinition::GetVec3Def());
			}
		}
		else
		{
			// SetAsset can activate registered, auto-activating Blueprint components.
			const bool bAutoActivate = NiagaraComponent->bAutoActivate;
			NiagaraComponent->bAutoActivate = false;
			NiagaraComponent->SetAsset(WeatherNiagaraSystem);
			NiagaraComponent->bAutoActivate = bAutoActivate;
		}

		for (const auto& Float : WeatherNiagaraOverrideFloat)
		{
			NiagaraComponent->SetVariableFloat(GetUserParameterName(Float.Key), Float.Value);
		}

		for (const auto& Int : WeatherNiagaraOverrideInt)
		{
			NiagaraComponent->SetVariableInt(GetUserParameterName(Int.Key), Int.Value);
		}

		for (const auto& Vector : WeatherNiagaraOverrideVector)
		{
			NiagaraComponent->SetVariableVec3(GetUserParameterName(Vector.Key), Vector.Value);
		}

		NiagaraComponent->Activate(true);
	}
}

void UStylizedSkyWeatherData::PostLoad()
{
	Super::PostLoad();
	if (WeatherNiagaraSystem_DEPRECATED && !WeatherNiagaraSettings.IsValid())
	{
		WeatherNiagaraSettings.WeatherNiagaraSystem = WeatherNiagaraSystem_DEPRECATED;
		WeatherNiagaraSettings.WeatherNiagaraOverrideFloat = MoveTemp(WeatherNiagaraOverrideFloat_DEPRECATED);
		WeatherNiagaraSettings.WeatherNiagaraOverrideInt = MoveTemp(WeatherNiagaraOverrideInt_DEPRECATED);
		WeatherNiagaraSettings.WeatherNiagaraOverrideVector = MoveTemp(WeatherNiagaraOverrideVector_DEPRECATED);
	}
	WeatherNiagaraSystem_DEPRECATED = nullptr;
}
