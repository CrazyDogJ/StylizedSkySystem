// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Engine/DataAsset.h"
#include "Rendering/ExponentialHeightFogData.h"
#include "StylizedSkyWeatherData.generated.h"

class USoundBase;
class UNiagaraComponent;
class UNiagaraSystem;

USTRUCT(BlueprintType)
struct STYLIZEDSKYSYSTEM_API FWeatherNiagaraSettings
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, EditAnywhere)
	UNiagaraSystem* WeatherNiagaraSystem = nullptr;

	UPROPERTY(BlueprintReadOnly, EditAnywhere)
	TMap<FString, float> WeatherNiagaraOverrideFloat;

	UPROPERTY(BlueprintReadOnly, EditAnywhere)
	TMap<FString, int> WeatherNiagaraOverrideInt;

	UPROPERTY(BlueprintReadOnly, EditAnywhere)
	TMap<FString, FVector> WeatherNiagaraOverrideVector;

	bool IsValid() const { return WeatherNiagaraSystem != nullptr; }
	void ApplyNiagaraSettings(UNiagaraComponent* NiagaraComponent, const FWeatherNiagaraSettings* Previous = nullptr) const;
};

UCLASS(BlueprintType)
class STYLIZEDSKYSYSTEM_API UStylizedSkyWeatherData : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Basic")
	FGameplayTag WeatherTag;
	
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Cloud")
	UMaterialInstance* WeatherCloudMaterialInstance = nullptr;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Fog")
	FExponentialHeightFogData SecondFogData;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Fog")
	FLinearColor FogInscatteringLuminance;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Light")
	float LightMultiplier = 1.0f;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Light")
	FLinearColor LightColorMultiplier = FLinearColor::White;
	
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Niagara")
	FWeatherNiagaraSettings WeatherNiagaraSettings;
	
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Niagara")
	TArray<FWeatherNiagaraSettings> AdditionalWeatherNiagaraSettings;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Sound")
	USoundBase* WeatherSound = nullptr;
	
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Sound")
	TArray<USoundBase*> AdditionalWeatherSounds;

	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Time", meta=(ClampMin="0"))
	float FadeTime = 5.0f;

	// A zero duration is an instant transition.
	float GetFadeAlphaSpeed() const { return FadeTime > 0.0f ? 1.0f / FadeTime : 0.0f; }

	virtual void PostLoad() override;

private:
	// Read pre-struct presets, including assets that have never been resaved.
	UPROPERTY()
	UNiagaraSystem* WeatherNiagaraSystem_DEPRECATED = nullptr;
	UPROPERTY()
	TMap<FString, float> WeatherNiagaraOverrideFloat_DEPRECATED;
	UPROPERTY()
	TMap<FString, int> WeatherNiagaraOverrideInt_DEPRECATED;
	UPROPERTY()
	TMap<FString, FVector> WeatherNiagaraOverrideVector_DEPRECATED;
};
