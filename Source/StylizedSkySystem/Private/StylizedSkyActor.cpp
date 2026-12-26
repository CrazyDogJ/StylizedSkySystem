
#include "StylizedSkyActor.h"

#include "Algo/BinarySearch.h"
#include "IndoorDetectionComponent.h"
#include "StylizedSkySubsystem.h"
#include "StylizedSkyWeatherData.h"
#include "NiagaraComponent.h"
#include "Components/AudioComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Curves/CurveLinearColor.h"
#include "Kismet/KismetMaterialLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Net/UnrealNetwork.h"
#if WITH_EDITOR
#include "LevelEditorViewport.h"
#endif

namespace
{
template<typename T>
T* CreateWeatherComponent(AActor* Owner, USceneComponent* Parent)
{
	T* Component = NewObject<T>(Owner, NAME_None, RF_Transient | RF_DuplicateTransient | RF_TextExportTransient);
	Component->bAutoActivate = false;
	Component->SetupAttachment(Parent);
	Component->RegisterComponent();
	return Component;
}

template<typename T>
void DestroyWeatherComponents(TArray<T>& Components)
{
	for (const auto& Entry : Components)
	{
		if (auto* Component = Entry.Get(); IsValid(Component))
		{
			Component->DestroyComponent();
		}
	}
	Components.Reset();
}
}

AStylizedSkyActor::AStylizedSkyActor(const FObjectInitializer& ObjectInitializer)
{
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	SetRootComponent(Root);
	
	DirectionalLight_Sun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Sun"));
	DirectionalLight_Moon = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Moon"));

	GlobalSkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
	SkyAtmosphereComponent = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("SkyAtmosphere"));
	CloudComponent = CreateDefaultSubobject<UVolumetricCloudComponent>(TEXT("VolumetricCloud"));
	ExponentialHeightFog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("ExponentialHeightFog"));

	IndoorDetectionComponent = CreateDefaultSubobject<UIndoorDetectionComponent>(TEXT("IndoorDetection"));
	IndoorDetectionComponent->ScanInterval = 1.0f;

	DirectionalLight_Sun->SetForwardShadingPriority(1);
	DirectionalLight_Moon->SetForwardShadingPriority(0);

	DirectionalLight_Sun->SetAtmosphereSunLightIndex(0);
	DirectionalLight_Moon->SetAtmosphereSunLightIndex(1);
	
	DirectionalLight_Sun->SetUseTemperature(true);
	DirectionalLight_Moon->SetUseTemperature(true);

	PostProcessComponent = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcessComp"));
	PostProcessComponent->bUnbound = true;
	
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;
	bAlwaysRelevant = true;
#if WITH_EDITOR
	bIsSpatiallyLoaded = false;
#endif
}

void AStylizedSkyActor::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);

	// Update directional light params
	UpdateSunMoon();
	UpdateSkyLight();
	ConstructCloud();
	PostProcessComponent->Settings = DefaultPostProcessSettings;
	if (!GetWorld()->IsGameWorld())
	{
		RefreshWeatherEffects(true);
	}
}

void AStylizedSkyActor::BeginPlay()
{
	if (!SunBaseline.IsSet())
	{
		SunBaseline = FLightBaseline{DirectionalLight_Sun->Intensity, DirectionalLight_Sun->GetLightColor()};
		MoonBaseline = FLightBaseline{DirectionalLight_Moon->Intensity, DirectionalLight_Moon->GetLightColor()};
		SkyBaseline = FLightBaseline{GlobalSkyLight->Intensity, GlobalSkyLight->GetLightColor()};
	}
	IndoorDetectionComponent->PrimitiveComponent = GetAudioComponent();
	// Older Blueprint classes may have serialized the original constructor binding.
	IndoorDetectionComponent->OnIndoorAlphaChanged.RemoveDynamic(this, &ThisClass::OnIndoorAlphaChanged);
	IndoorDetectionComponent->OnIndoorAlphaChanged.AddUniqueDynamic(this, &ThisClass::HandleIndoorAlphaChanged);
	if (!CloudMaterialInstance && CloudMaterial)
	{
		ConstructCloud();
	}
	RefreshWeatherEffects();
	
	Super::BeginPlay();

	if (const auto Subsystem = GetWorld()->GetSubsystem<UStylizedSkySubsystem>())
	{
		Subsystem->SkyActor = this;
	}
}

void AStylizedSkyActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	IndoorDetectionComponent->OnIndoorAlphaChanged.RemoveDynamic(this, &ThisClass::HandleIndoorAlphaChanged);
	ClearAdditionalWeatherEffects();
	if (auto* Subsystem = GetWorld()->GetSubsystem<UStylizedSkySubsystem>(); Subsystem && Subsystem->SkyActor == this)
	{
		Subsystem->SkyActor = nullptr;
	}
	Super::EndPlay(EndPlayReason);
}

void AStylizedSkyActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	UpdateDayTime(DeltaSeconds);
	UpdateWeather(DeltaSeconds);
	UpdateSunMoon();
	UpdateSkyLight();
	UpdatePostProcess();
}

void AStylizedSkyActor::GetLifetimeReplicatedProps(TArray<class FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(AStylizedSkyActor, RawDayTime);
	DOREPLIFETIME(AStylizedSkyActor, Day);
	DOREPLIFETIME(AStylizedSkyActor, PreviousWeatherPreset);
	DOREPLIFETIME(AStylizedSkyActor, WeatherPreset);
	DOREPLIFETIME(AStylizedSkyActor, WeatherAlpha);
}

UNiagaraComponent* AStylizedSkyActor::GetNiagaraComponent_Implementation() const
{
	return nullptr;
}

UAudioComponent* AStylizedSkyActor::GetAudioComponent_Implementation() const
{
	return nullptr;
}

void AStylizedSkyActor::ConstructCloud()
{
	CloudMaterialInstance = UKismetMaterialLibrary::CreateDynamicMaterialInstance(this, CloudMaterial);
	CloudComponent->SetMaterial(CloudMaterialInstance);
}

void AStylizedSkyActor::ProcessEvents(const float OldTime, const float NewTime)
{
	TimeTriggerIndex = Algo::UpperBoundBy(TimeTriggerTasks, OldTime, &FTimeTriggerTask::TriggerTime);
	while (TimeTriggerTasks.IsValidIndex(TimeTriggerIndex) && TimeTriggerTasks[TimeTriggerIndex].TriggerTime <= NewTime)
	{
		// A Blueprint callback can register or remove tasks, including its own task.
		const FTimeTriggerTask Task = TimeTriggerTasks[TimeTriggerIndex];
		Task.Trigger();
		TimeTriggerIndex = Algo::UpperBoundBy(TimeTriggerTasks, Task.TriggerTime, &FTimeTriggerTask::TriggerTime);
	}
}

void AStylizedSkyActor::UpdateDayTime(float DeltaSeconds)
{
	float OldTime = RawDayTime;
	double NewTime = OldTime + static_cast<double>(DeltaSeconds) * TimeFlowSpeed;
	if (NewTime < OldTime || TimeTriggerTasks.IsEmpty())
	{
		const int32 DaysCrossed = FMath::FloorToInt(NewTime / DAY_MAX_TIME);
		NewTime -= static_cast<double>(DaysCrossed) * DAY_MAX_TIME;
		Day += DaysCrossed;
		RawDayTime = NewTime;
		TimeTriggerIndex = Algo::UpperBoundBy(TimeTriggerTasks, RawDayTime, &FTimeTriggerTask::TriggerTime);
		return;
	}

	while (NewTime >= DAY_MAX_TIME)
	{
		RawDayTime = DAY_MAX_TIME;
		ProcessEvents(OldTime, RawDayTime);
		++Day;
		NewTime -= DAY_MAX_TIME;
		OldTime = -1.0f; // Include triggers at midnight on the new day.
	}
	RawDayTime = NewTime;
	ProcessEvents(OldTime, RawDayTime);
}

void AStylizedSkyActor::UpdateSkyLight() const
{
	const float NormalizedDayTime = RawDayTime / DAY_MAX_TIME;
	if (SkyLightColorCurve || SkyBaseline.IsSet())
	{
		const auto Color = SkyLightColorCurve ? SkyLightColorCurve->GetLinearColorValue(NormalizedDayTime) : SkyBaseline->Color;
		GlobalSkyLight->SetLightColor(Color * GetWeatherLightColor());
	}
	if (SkyLightDensityCurve || SkyBaseline.IsSet())
	{
		const float Density = SkyLightDensityCurve ? SkyLightDensityCurve->GetFloatValue(NormalizedDayTime) : SkyBaseline->Intensity;
		GlobalSkyLight->SetIntensity(Density * GetWeatherLightMultiplier());
	}
}

void AStylizedSkyActor::UpdateSunMoonAngle() const
{
	const float NormalizedTime = FMath::Fmod(RawDayTime, DAY_MAX_TIME) / DAY_MAX_TIME;
	const float SunPitch = NormalizedTime * 360.f + 90.f; // -90° = Sun rise
	
	DirectionalLight_Sun->SetWorldRotation(FRotator(SunPitch, SunYaw, SunRoll));
	DirectionalLight_Moon->SetWorldRotation(FRotator(SunPitch + 180.f + AdditionalMoonPitch, MoonYaw, MoonRoll));

	// Priority
	if (DirectionalLight_Sun->GetComponentRotation().Pitch <= 0.f)
	{
		DirectionalLight_Sun->SetForwardShadingPriority(1);
		DirectionalLight_Moon->SetForwardShadingPriority(0);

		DirectionalLight_Sun->SetAtmosphereSunLightIndex(0);
		DirectionalLight_Moon->SetAtmosphereSunLightIndex(1);
	}
	else
	{
		DirectionalLight_Sun->SetForwardShadingPriority(0);
		DirectionalLight_Moon->SetForwardShadingPriority(1);

		DirectionalLight_Sun->SetAtmosphereSunLightIndex(1);
		DirectionalLight_Moon->SetAtmosphereSunLightIndex(0);
	}
}

void AStylizedSkyActor::UpdateSunMoonVisual() const
{
	const float NormalizedDayTime = RawDayTime / DAY_MAX_TIME;
	if (SunLightColorCurve || SunBaseline.IsSet())
	{
		const FLinearColor Color = SunLightColorCurve ? SunLightColorCurve->GetLinearColorValue(NormalizedDayTime) : SunBaseline->Color;
		DirectionalLight_Sun->SetLightColor(Color * GetWeatherLightColor());
	}

	if (MoonLightColorCurve || MoonBaseline.IsSet())
	{
		const FLinearColor Color = MoonLightColorCurve ? MoonLightColorCurve->GetLinearColorValue(NormalizedDayTime) : MoonBaseline->Color;
		DirectionalLight_Moon->SetLightColor(Color * GetWeatherLightColor());
	}

	if (SunLightDensityCurve)
	{
		if (DirectionalLight_Sun->GetComponentRotation().Pitch <= 0.0f)
		{
			DirectionalLight_Sun->SetVisibility(true);
			DirectionalLight_Sun->SetIntensity(GetSunIntensity(NormalizedDayTime) * GetWeatherLightMultiplier());
			DirectionalLight_Sun->SetCastShadows(true);
		}
		else
		{
			// Avoid underground directional light.
			DirectionalLight_Sun->SetVisibility(false);
			DirectionalLight_Sun->SetCastShadows(false);
		}
	}
	else if (SunBaseline.IsSet())
	{
		DirectionalLight_Sun->SetIntensity(GetSunIntensity(NormalizedDayTime) * GetWeatherLightMultiplier());
	}

	if (MoonLightDensityCurve)
	{
		if (DirectionalLight_Moon->GetComponentRotation().Pitch < 0.0f)
		{
			DirectionalLight_Moon->SetVisibility(true);
			DirectionalLight_Moon->SetIntensity(GetMoonIntensity(NormalizedDayTime) * GetWeatherLightMultiplier());
			DirectionalLight_Moon->SetCastShadows(true);
		}
		else
		{
			// Avoid underground directional light.
			DirectionalLight_Moon->SetVisibility(false);
			DirectionalLight_Moon->SetCastShadows(false);
		}
	}
	else if (MoonBaseline.IsSet())
	{
		DirectionalLight_Moon->SetIntensity(GetMoonIntensity(NormalizedDayTime) * GetWeatherLightMultiplier());
	}

	if (SunLightTemperature)
	{
		DirectionalLight_Sun->SetTemperature(SunLightTemperature->GetFloatValue(NormalizedDayTime));
	}
	
	if (MoonLightTemperature)
	{
		DirectionalLight_Moon->SetTemperature(MoonLightTemperature->GetFloatValue(NormalizedDayTime));
	}
}

void AStylizedSkyActor::UpdateSunMoon()
{
	CurrentMoonPhase = GetMoonPhaseData();
	UpdateSunMoonAngle();
	UpdateSunMoonVisual();
}

void AStylizedSkyActor::UpdatePostProcess() const
{
	PostProcessComponent->Settings = DefaultPostProcessSettings;
}

void AStylizedSkyActor::RefreshWeatherEffects(bool bImmediate)
{
	if (GetNetMode() == NM_DedicatedServer)
	{
		return;
	}

	if (bImmediate)
	{
		ClearAdditionalWeatherEffects();
	}
	else
	{
		DestroyWeatherComponents(AdditionalWeatherNiagaraComponents);
	}
	UNiagaraComponent* Primary = GetNiagaraComponent();
	if (Primary)
	{
		if (WeatherPreset && WeatherPreset->WeatherNiagaraSettings.IsValid())
		{
			WeatherPreset->WeatherNiagaraSettings.ApplyNiagaraSettings(Primary, &AppliedPrimaryNiagaraSettings);
			AppliedPrimaryNiagaraSettings = WeatherPreset->WeatherNiagaraSettings;
		}
		else
		{
			Primary->Deactivate();
			if (bImmediate)
			{
				Primary->SetAsset(nullptr);
				AppliedPrimaryNiagaraSettings = {};
			}
		}
	}

	if (WeatherPreset)
	{
		USceneComponent* Parent = Primary ? Primary : GetRootComponent();
		for (const FWeatherNiagaraSettings& Settings : WeatherPreset->AdditionalWeatherNiagaraSettings)
		{
			if (Settings.IsValid())
			{
				UNiagaraComponent* Component = CreateWeatherComponent<UNiagaraComponent>(this, Parent);
				AdditionalWeatherNiagaraComponents.Add(Component);
				Settings.ApplyNiagaraSettings(Component);
			}
		}
	}
	UpdateAudioAsset(bImmediate);
}

float AStylizedSkyActor::GetWeatherFadeTime() const
{
	const auto* Preset = WeatherPreset ? WeatherPreset : PreviousWeatherPreset;
	return Preset ? FMath::Max(0.0f, Preset->FadeTime) : 0.0f;
}

void AStylizedSkyActor::UpdateAudioAsset(bool bImmediate)
{
	const float FadeTime = bImmediate ? 0.0f : GetWeatherFadeTime();
	UAudioComponent* Primary = GetAudioComponent();
	if (Primary)
	{
		USoundBase* Sound = WeatherPreset ? WeatherPreset->WeatherSound : nullptr;
		if (Sound)
		{
			if (Primary->Sound != Sound || !Primary->IsPlaying() || Primary->GetPlayState() == EAudioComponentPlayState::FadingOut)
			{
				Primary->Stop();
				Primary->SetSound(Sound);
				Primary->FadeIn(FadeTime);
			}
		}
		else if (FadeTime > 0.0f)
		{
			Primary->FadeOut(FadeTime, 0.0f);
		}
		else
		{
			Primary->Stop();
			Primary->SetSound(nullptr);
		}
	}

	// Match by sound so a loop common to both presets keeps its playback position.
	auto Outgoing = MoveTemp(AdditionalWeatherAudioComponents);
	if (WeatherPreset)
	{
		USceneComponent* Parent = Primary ? Primary : GetRootComponent();
		for (USoundBase* Sound : WeatherPreset->AdditionalWeatherSounds)
		{
			if (!Sound)
			{
				continue;
			}
			const int32 Index = Outgoing.IndexOfByPredicate([Sound](const auto& Entry)
			{
				return IsValid(Entry.Get()) && Entry->Sound == Sound;
			});
			if (Index != INDEX_NONE)
			{
				UAudioComponent* Shared = Outgoing[Index];
				if (!Shared->IsPlaying())
				{
					Shared->FadeIn(FadeTime);
				}
				AdditionalWeatherAudioComponents.Add(Shared);
				Outgoing.RemoveAtSwap(Index);
				continue;
			}
			UAudioComponent* Component = CreateWeatherComponent<UAudioComponent>(this, Parent);
			Component->bStopWhenOwnerDestroyed = true;
			Component->SetVolumeMultiplier(Primary ? Primary->VolumeMultiplier : FMath::Clamp(1.0f - IndoorDetectionComponent->IndoorAlpha, 0.2f, 1.0f));
			Component->SetSound(Sound);
			AdditionalWeatherAudioComponents.Add(Component);
			Component->FadeIn(FadeTime);
		}
	}

	FadingWeatherAudioComponents.RemoveAll([](const auto& Entry) { return !Entry.IsValid(); });
	for (UAudioComponent* Component : Outgoing)
	{
		if (IsValid(Component))
		{
			if (FadeTime > 0.0f && Component->IsPlaying())
			{
				Component->bAutoDestroy = true;
				FadingWeatherAudioComponents.Add(Component);
				Component->FadeOut(FadeTime, 0.0f);
			}
			else
			{
				Component->DestroyComponent();
			}
		}
	}
}

void AStylizedSkyActor::ClearAdditionalWeatherEffects()
{
	DestroyWeatherComponents(AdditionalWeatherNiagaraComponents);
	DestroyWeatherComponents(AdditionalWeatherAudioComponents);
	DestroyWeatherComponents(FadingWeatherAudioComponents);
}

void AStylizedSkyActor::SetWeatherPreset(UStylizedSkyWeatherData* InWeatherData)
{
	if (GetWorld() && GetWorld()->IsGameWorld() && !HasAuthority())
	{
		return;
	}
	if (WeatherPreset != InWeatherData)
	{
		PreviousWeatherPreset = WeatherPreset;
		WeatherPreset = InWeatherData;
		WeatherAlpha = GetWeatherFadeTime() > 0.0f ? 0.0f : 1.0f;
		OnRep_WeatherPreset();
	}
}

void AStylizedSkyActor::OnRep_WeatherPreset()
{
	if (HasActorBegunPlay() || IsActorBeginningPlay() || (GetWorld() && !GetWorld()->IsGameWorld()))
	{
		RefreshWeatherEffects();
	}
}

void AStylizedSkyActor::UpdateWeather(float DeltaTime)
{
	const float FadeTime = GetWeatherFadeTime();
	WeatherAlpha = FadeTime > 0.0f ? FMath::Clamp(WeatherAlpha + DeltaTime / FadeTime, 0.0f, 1.0f) : 1.0f;

	if (CloudMaterialInstance)
	{
		CloudMaterialInstance->K2_InterpolateMaterialInstanceParams(GetPreviousCloudMaterialInstance(), GetCurrentCloudMaterialInstance(), WeatherAlpha);
	}

	// Interp fog
	FExponentialHeightFogData PrevFogData;
	FLinearColor PrevFogColor;
	GetPreviousFogSettings(PrevFogData, PrevFogColor);
	FExponentialHeightFogData FogData;
	FLinearColor FogColor;
	GetCurrentFogSettings(FogData, FogColor);
	ExponentialHeightFog->SetSecondFogDensity(FMath::Lerp(PrevFogData.FogDensity, FogData.FogDensity, WeatherAlpha));
	ExponentialHeightFog->SetSecondFogHeightFalloff(FMath::Lerp(PrevFogData.FogHeightFalloff, FogData.FogHeightFalloff, WeatherAlpha));
	ExponentialHeightFog->SetSecondFogHeightOffset(FMath::Lerp(PrevFogData.FogHeightOffset, FogData.FogHeightOffset, WeatherAlpha));
	ExponentialHeightFog->SetFogInscatteringColor(FMath::Lerp(PrevFogColor, FogColor, WeatherAlpha));
}

UMaterialInstance* AStylizedSkyActor::GetPreviousCloudMaterialInstance() const
{
	return PreviousWeatherPreset && PreviousWeatherPreset->WeatherCloudMaterialInstance ? PreviousWeatherPreset->WeatherCloudMaterialInstance : CloudMaterial;
}

UMaterialInstance* AStylizedSkyActor::GetCurrentCloudMaterialInstance() const
{
	return WeatherPreset && WeatherPreset->WeatherCloudMaterialInstance ? WeatherPreset->WeatherCloudMaterialInstance : CloudMaterial;
}

void AStylizedSkyActor::GetPreviousFogSettings(FExponentialHeightFogData& OutData,
	FLinearColor& InscatteringLuminance) const
{
	const auto Default = Cast<AStylizedSkyActor>(GetClass()->GetDefaultObject());
	const auto DefaultSecondFogData = Default->ExponentialHeightFog->SecondFogData;
	const auto DefaultFogInscatteringLuminance = Default->ExponentialHeightFog->FogInscatteringLuminance;
	OutData = PreviousWeatherPreset ? PreviousWeatherPreset->SecondFogData : DefaultSecondFogData;
	InscatteringLuminance = PreviousWeatherPreset ? PreviousWeatherPreset->FogInscatteringLuminance : DefaultFogInscatteringLuminance;
}

void AStylizedSkyActor::GetCurrentFogSettings(FExponentialHeightFogData& OutData,
	FLinearColor& InscatteringLuminance) const
{
	const auto Default = Cast<AStylizedSkyActor>(GetClass()->GetDefaultObject());
	const auto DefaultSecondFogData = Default->ExponentialHeightFog->SecondFogData;
	const auto DefaultFogInscatteringLuminance = Default->ExponentialHeightFog->FogInscatteringLuminance;
	OutData = WeatherPreset ? WeatherPreset->SecondFogData : DefaultSecondFogData;
	InscatteringLuminance = WeatherPreset ? WeatherPreset->FogInscatteringLuminance : DefaultFogInscatteringLuminance;
}

float AStylizedSkyActor::GetWeatherLightMultiplier() const
{
	return FMath::Lerp(PreviousWeatherPreset ? PreviousWeatherPreset->LightMultiplier : 1.0f,
		WeatherPreset ? WeatherPreset->LightMultiplier : 1.0f, WeatherAlpha);
}

FLinearColor AStylizedSkyActor::GetWeatherLightColor() const
{
	return FMath::Lerp(PreviousWeatherPreset ? PreviousWeatherPreset->LightColorMultiplier : FLinearColor::White,
		WeatherPreset ? WeatherPreset->LightColorMultiplier : FLinearColor::White, WeatherAlpha);
}

#if WITH_EDITOR
bool AStylizedSkyActor::GetLevelViewportCameraInfo(FVector& CameraLocation, FRotator& CameraRotation)
{
	bool RetVal = false;
	CameraLocation = FVector::ZeroVector;
	CameraRotation = FRotator::ZeroRotator;

	if (!GEditor)
	{
		return false;
	}

	for (FLevelEditorViewportClient* LevelVC : GEditor->GetLevelViewportClients())
	{
		if (LevelVC && LevelVC->IsPerspective())
		{
			CameraLocation = LevelVC->GetViewLocation();
			CameraRotation = LevelVC->GetViewRotation();
			RetVal = true;

			break;
		}
	}

	return RetVal;
}
#endif

bool AStylizedSkyActor::GetEditorViewportCameraInfo(FVector& Location, FRotator& Rotation) const
{
	Location = FVector::ZeroVector;
	Rotation = FRotator::ZeroRotator;
	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	if (World->IsGameWorld())
	{
		if (const auto LocalController = World->GetFirstLocalPlayerFromController())
		{
			if (LocalController->PlayerController && LocalController->PlayerController->PlayerCameraManager)
			{
				Location = LocalController->PlayerController->PlayerCameraManager->GetCameraLocation();
				Rotation = LocalController->PlayerController->PlayerCameraManager->GetCameraRotation();
				return true;
			}
		}
		return false;
	}

#if WITH_EDITOR
	return GetLevelViewportCameraInfo(Location, Rotation);
#else
	return false;
#endif
}

FTimespan AStylizedSkyActor::GetDayTime() const
{
	return FTimespan::FromSeconds(RawDayTime);
}

FDateTime AStylizedSkyActor::GetDateTime() const
{
	auto NewDateTime = FDateTime();
	const auto NewDayTimeSpan = FTimespan::FromDays(Day);
	const auto NewDayTime = GetDayTime();
	NewDateTime += NewDayTimeSpan + NewDayTime;
	return NewDateTime;
}

FDateTime AStylizedSkyActor::SecondsToDateTime(double InSeconds)
{
	// 先构造一个时间跨度
	FTimespan TimeSpan = FTimespan::FromSeconds(InSeconds);

	// 以 0001-01-01 00:00:00 为基准，加上 TimeSpan
	return FDateTime(1, 1, 1, 0, 0, 0) + TimeSpan;
}

float AStylizedSkyActor::DateTimeToSeconds(FDateTime DateTime)
{
	const auto TimeSpan = FTimespan(DateTime.GetHour(), DateTime.GetMinute(), DateTime.GetSecond());
	return TimeSpan.GetTotalSeconds();
}

void AStylizedSkyActor::InsertTask(const float InRawDayTime, const FTimeTriggerTask& TriggerTask)
{
	const int32 Index = Algo::LowerBoundBy(TimeTriggerTasks, InRawDayTime, &FTimeTriggerTask::TriggerTime);
	TimeTriggerTasks.Insert(TriggerTask, Index);
	TimeTriggerIndex = Algo::UpperBoundBy(TimeTriggerTasks, RawDayTime, &FTimeTriggerTask::TriggerTime);
}

FMoonPhaseData AStylizedSkyActor::GetMoonPhaseData() const
{
	float Phase = FMath::Fmod((float)Day, LUNAR_CYCLE) / LUNAR_CYCLE;
	float Illumination = 0.5f * (1.0f - FMath::Cos(Phase * 2.0f * PI));
	float Angle = FMath::Sin(Phase * 2.0f * PI);

	FMoonPhaseData Data;
	Data.Phase = Phase;
	Data.Illumination = FMath::Clamp(Illumination, MoonPhaseIlluminateClamp.X, MoonPhaseIlluminateClamp.Y);
	Data.Angle = Angle;

	return Data;
}

void AStylizedSkyActor::RegisterTimeTriggerEvent(const float InRawDayTime, FTimeTriggerEvent TriggerEvent)
{
	const auto Found = TimeTriggerTasks.FindByPredicate([InRawDayTime](const FTimeTriggerTask& TriggerTask)
	{
		return TriggerTask.TriggerTime == InRawDayTime;
	});

	if (Found)
	{
		Found->TriggerEvents.Add(TriggerEvent);
	}
	else
	{
		auto NewTask = FTimeTriggerTask();
		NewTask.TriggerTime = InRawDayTime;
		NewTask.TriggerEvents.Add(TriggerEvent);
		InsertTask(InRawDayTime, NewTask);
	}
}

void AStylizedSkyActor::UnregisterTimeTriggerEvent(FTimeTriggerEvent TriggerEvent)
{
	TimeTriggerTasks.RemoveAll([&TriggerEvent](FTimeTriggerTask& Task)
	{
		Task.TriggerEvents.Remove(TriggerEvent);
		return Task.TriggerEvents.IsEmpty();
	});
	TimeTriggerIndex = Algo::UpperBoundBy(TimeTriggerTasks, RawDayTime, &FTimeTriggerTask::TriggerTime);
}

void AStylizedSkyActor::HandleIndoorAlphaChanged(float NewAlpha)
{
	OnIndoorAlphaChanged(NewAlpha);
	// Honor the volume chosen by a Blueprint override for the primary component.
	const UAudioComponent* Primary = GetAudioComponent();
	const float Volume = Primary ? Primary->VolumeMultiplier : FMath::Clamp(1.0f - NewAlpha, 0.2f, 1.0f);
	for (UAudioComponent* Component : AdditionalWeatherAudioComponents)
	{
		if (IsValid(Component))
		{
			Component->SetVolumeMultiplier(Volume);
		}
	}
	for (const auto& Entry : FadingWeatherAudioComponents)
	{
		if (auto* Component = Entry.Get())
		{
			Component->SetVolumeMultiplier(Volume);
		}
	}
}

void AStylizedSkyActor::OnIndoorAlphaChanged_Implementation(float NewAlpha)
{
	if (const auto AudioComp = GetAudioComponent())
	{
		AudioComp->SetVolumeMultiplier(FMath::Clamp(1 - NewAlpha, 0.2f, 1.0f));
	}
}

float AStylizedSkyActor::GetMoonIntensity(const float& NormalizedDayTime) const
{
	if (MoonLightDensityCurve)
	{
		return MoonLightDensityCurve->GetFloatValue(NormalizedDayTime) * CurrentMoonPhase.Illumination;
	}

	return MoonBaseline.IsSet() ? MoonBaseline->Intensity : DirectionalLight_Moon->Intensity;
}

float AStylizedSkyActor::GetSunIntensity(const float& NormalizedDayTime) const
{
	if (SunLightDensityCurve)
	{
		return SunLightDensityCurve->GetFloatValue(NormalizedDayTime);
	}
	
	return SunBaseline.IsSet() ? SunBaseline->Intensity : DirectionalLight_Sun->Intensity;
}

#if WITH_EDITOR
bool AStylizedSkyActor::ShouldTickIfViewportsOnly() const
{
	return true;
}

void AStylizedSkyActor::TickActor(float DeltaTime, enum ELevelTick TickType, FActorTickFunction& ThisTickFunction)
{
	if (!GetWorld()->IsGameWorld())
	{
		FEditorScriptExecutionGuard ScriptGuard;
		EditorTick(DeltaTime);
		UpdateWeather(DeltaTime);
		UpdateSunMoon();
		UpdateSkyLight();
		UpdatePostProcess();
	}
	else
	{
		Super::TickActor(DeltaTime, TickType, ThisTickFunction);
	}
}
#endif
