Feature: Collect a complete VMF decode result

  Scenario: Inspect a VMF envelope without a payload registry
    Given a synthetic VMF packet with an unregistered body schema
    When I inspect the complete VMF envelope
    Then the owned header identifies the unregistered message

  Scenario: Keep an inspected envelope in caller storage
    Given a synthetic VMF packet with an unregistered body schema
    When I inspect the envelope into my own aligned buffer
    Then the owned header identifies the unregistered message
