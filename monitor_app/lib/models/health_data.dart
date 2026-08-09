class HealthData {
  int heartRate;
  int spo2;
  String bloodPressure;
  int steps;

  HealthData({
    this.heartRate = 0,
    this.spo2 = 0,
    this.bloodPressure = '--/--',
    this.steps = 0,
  });

  factory HealthData.fromJson(Map<String, dynamic> json) {
    return HealthData(
      heartRate: json['hr'] ?? 0,
      spo2: json['spo2'] ?? 0,
      bloodPressure: json['bp'] ?? '--/--',
      steps: json['steps'] ?? 0,
    );
  }
}
